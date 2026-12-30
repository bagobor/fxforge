"""A live session from end to end: two headless editors, driven through fxtool.

Run by ctest (see CMakeLists.txt), or by hand:
    python3 tests/live_test.py FXFORGE FXTOOL SOURCE_DIR WORK_DIR
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

fxforge, fxtool, source, work = sys.argv[1:5]
# short: a socket's path has about 100 bytes
runtime = tempfile.mkdtemp(prefix="fxl")
env = dict(os.environ, FXFORGE_RUNTIME_DIR=runtime)


class Refused(Exception):
    def __init__(self, error):
        super().__init__(error)
        self.code = error.get("code")


def call(tool, **args):
    run = subprocess.run([fxtool, "call", tool, json.dumps(args)], env=env, capture_output=True,
                         encoding="utf-8", timeout=60)
    out = json.loads(run.stdout)
    if run.returncode != 0:
        raise Refused(json.loads(out["error"]))
    return out


def refusal(tool, **args):
    try:
        call(tool, **args)
    except Refused as refused:
        return refused.code
    return None


def check(ok, what):
    if not ok:
        raise AssertionError(what)
    print("ok", what)


def read(path):
    with open(path, "rb") as f:
        return f.read()


def picture(window):
    return read(call("editor_capture", **window)["image"])


def edit(window, label, *ops, revision=None):
    if revision is None:
        revision = call("editor_state", **window)["revision"]
    return call("editor_apply", expectedRevision=revision, undoLabel=label, ops=list(ops), **window)


def value(track, prop, new):
    return {"op": "set", "trackId": track, "id": prop, "value": new}


def main(editors, logs):
    shutil.rmtree(work, ignore_errors=True)
    effects = []
    for name in ("a", "b"):
        shutil.copytree(os.path.join(source, "samples"), os.path.join(work, name, "samples"))
        effects.append(os.path.join(work, name, "samples", "effects", "arcane_burst.fxeffect"))
        logs.append(os.path.join(work, name + ".log"))
        with open(logs[-1], "w") as log:
            editors.append(subprocess.Popen(
                [fxforge, effects[-1], "--headless", "--listen", "--mute", "--width", "960", "--height", "640",
                 "--camera", "0 1 0 7 35 22"], env=env, stdout=log, stderr=subprocess.STDOUT))

    deadline = time.time() + 90  # a software Vulkan device starts slowly
    while True:
        check_running = [e.poll() for e in editors]
        if check_running != [None, None]:
            raise AssertionError("an editor quit: %s" % check_running)
        sessions = call("editor_sessions")["sessions"]
        if len(sessions) == 2 and not any(s.get("busy") for s in sessions):
            break
        if time.time() > deadline:
            raise AssertionError("two windows were not listed: %s" % sessions)
        time.sleep(0.2)

    # A1: two copies of one effect, told apart and viewed apart
    windows = []
    for effect in effects:
        mine = [s for s in sessions if os.path.samefile(s["path"], effect)]
        check(len(mine) == 1, "the window of %s is listed" % os.path.relpath(effect, work))
        windows.append({"session": mine[0]["session"], "document": mine[0]["document"]})
    a, b = windows
    check(a["session"] != b["session"] and sessions[0]["name"] == sessions[1]["name"],
          "A1 two sessions, different ids, one effect name")
    ids = {t["name"]: t["id"] for t in call("editor_state", **a)["tracks"]}
    smoke = [ids["motes"], ids["smoke"]]
    edit(a, "group the smoke", {"op": "group.set", "name": "Smoke", "trackIds": smoke})
    check(abs(call("editor_view", timeS=2.29, **a)["timeS"] - 2.29) < 1e-3, "A1 seeks to 2.29 s")
    whole = picture(a)
    soloed = call("editor_view", solo={"group": "Smoke"}, **a)["solo"]
    check(sorted(soloed) == sorted(smoke), "A1 the window solos the group")
    check(call("editor_state", **b)["solo"] == [], "A1 the other window keeps its view")
    check(picture(a) != whole, "A1 solo changes the picture")
    call("editor_view", solo=None, **a)
    check(picture(a) == whole, "A1 clearing solo brings the same picture back")

    before = read(effects[1])
    call("editor_view", timeS=2.29, solo={"trackIds": smoke}, **b)
    check(call("editor_state", **b)["dirty"] is False and read(effects[1]) == before,
          "a view solo leaves the effect clean and its file alone")

    # A2: edits are one step each, undone and redone to the same pixels
    on_disk = read(effects[0])
    start = call("editor_state", **a)["revision"]
    edit(a, "brighter crystals", value(ids["crystals"], "mesh.emissive", 8))
    edited = picture(a)
    check(edited != whole, "A2 an edit shows at once")
    call("editor_action", action="undo", **a)
    check(picture(a) == whole, "A2 undo brings the first picture back")
    call("editor_action", action="redo", **a)
    check(picture(a) == edited, "A2 redo brings the edited one back")

    # tracks, stages and events change in the open window too, a whole edit one step
    before_tracks = call("editor_state", **a)["tracks"]
    added = edit(a, "a second burst",
                 {"op": "track.duplicate", "trackId": ids["crystals"], "name": "more crystals", "as": "copy"},
                 value("copy", "track.position", [1.5, 1, 0]),
                 {"op": "track.add", "type": "events", "name": "cues", "as": "cues"},
                 {"op": "events.set", "trackId": "cues", "events": [{"time": 0.5, "name": "hit"}]},
                 {"op": "stages.set", "stages": [{"name": "all", "start": 0}]})["added"]
    tracks = {t["name"]: t["id"] for t in call("editor_state", **a)["tracks"]}
    check(sorted(t["id"] for t in added) == sorted([tracks["more crystals"], tracks["cues"]]),
          "tracks are added to the open window, and the answer names them")
    check(picture(a) != edited, "the new track shows at once")
    call("editor_action", action="undo", **a)
    check(call("editor_state", **a)["tracks"] == before_tracks and picture(a) == edited,
          "one undo takes the tracks, events and stages back")
    check(refusal("editor_apply", expectedRevision=start, undoLabel="late", ops=[value(ids["crystals"],
          "mesh.emissive", 2)], **a) == "revision_conflict", "A2 a stale revision conflicts")
    revision = call("editor_state", **a)["revision"]
    check(refusal("editor_apply", expectedRevision=revision, undoLabel="half", ops=[
        value(ids["crystals"], "mesh.emissive", 2), value(999, "mesh.emissive", 2)], **a) == "invalid_op",
        "A2 a batch with a bad id is refused")
    check(call("editor_state", **a)["revision"] == revision and picture(a) == edited,
          "A2 and nothing of it applied")

    # particles are simulated again after an edit, with no seek
    call("editor_view", solo={"trackIds": [ids["smoke"]]}, **a)
    small = picture(a)
    edit(a, "bigger smoke", value(ids["smoke"], "emitter.sizeOverLife", 3))
    check(picture(a) != small, "an emitter edit shows at once")

    check(read(effects[0]) == on_disk, "the file is untouched before a save")
    saved = call("editor_action", action="save", **a)
    check(saved["dirty"] is False and read(effects[0]) != on_disk, "save writes it")

    # an idle window answers as requests arrive, not at its next look
    # (b has had no message to fade, so nothing keeps it drawing)
    time.sleep(1.0)
    began = time.time()
    for _ in range(20):
        call("editor_state", **b)
    spent = time.time() - began
    check(spent < 2.5, "twenty questions to an idle window take %.2f s" % spent)

    # a list open in a window: what it will change is the selected track
    third = os.path.join(work, "c", "samples")
    shutil.copytree(os.path.join(source, "samples"), third)
    logs.append(os.path.join(work, "c.log"))
    with open(logs[-1], "w") as log:
        editors.append(subprocess.Popen(
            [os.path.abspath(fxforge), os.path.abspath(os.path.join(third, "effects", "fire_fountain.fxeffect")),
             "--headless", "--listen", "--mute", "--no-dialogs", "--select", "0",
             # the inspector's texture list, as in dropdown_test.cmake; the
             # picture after the click says the list is open. A step cannot
             # hold a space, so it is named from the window's own folder
             "--input", "move 1300 500; scroll -30; click 1418 540; shot list_open.png"],
            cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT))
    deadline = time.time() + 90
    while True:
        c = [s for s in call("editor_sessions")["sessions"] if s.get("name") and s["session"] not in
             (a["session"], b["session"])]
        if c:
            break
        if time.time() > deadline or editors[-1].poll() is not None:
            raise AssertionError("the third window was not listed")
        time.sleep(0.2)
    c = {"session": c[0]["session"], "document": c[0]["document"]}
    # the clicks take some frames, and a frame takes as long as the machine does
    while not os.path.exists(os.path.join(work, "list_open.png")):
        if time.time() > deadline or editors[-1].poll() is not None:
            raise AssertionError("the third window did not run its clicks")
        time.sleep(0.2)
    tracks = [t["id"] for t in call("editor_state", **c)["tracks"]]
    check(refusal("editor_view", select=[tracks[1]], **c) == "editor_busy",
          "an open list keeps a client from selecting another track")
    check(call("editor_capture", **c)["width"] > 0, "but not from looking")

    # asked to listen and nothing else to do: not being able to is a failure
    open_to_all = tempfile.mkdtemp(prefix="fxo")
    os.chmod(open_to_all, 0o755)
    try:
        deaf = subprocess.run([fxforge, effects[0], "--headless", "--listen", "--mute"], capture_output=True,
                              encoding="utf-8", timeout=90, env=dict(os.environ, FXFORGE_RUNTIME_DIR=open_to_all))
        check(deaf.returncode == 1 and "not listening" in deaf.stderr,
              "a headless editor that cannot listen exits with the reason")
    finally:
        shutil.rmtree(open_to_all)

    # the camera is part of the view: it turns for one window, and turns back
    home = call("editor_state", **a)["camera"]
    front = picture(a)
    moved = call("editor_view", camera={"yaw": home["yaw"] + 90, "pitch": 200, "distance": 9}, **a)["camera"]
    check(abs(moved["distance"] - 9) < 1e-3 and 80 < moved["pitch"] <= 90 and moved["target"] == home["target"],
          "a client moves the camera, within the limits the mouse has")
    check(picture(a) != front, "and the picture is taken from there")
    call("editor_view", camera={k: home[k] for k in ("target", "distance", "yaw", "pitch")}, **a)
    check(picture(a) == front, "moving it back brings the same picture")

    # groups: made, changed and deleted by the editor's own commands
    grouped = os.path.join(work, "g", "samples")
    shutil.copytree(os.path.join(source, "samples"), grouped)
    grouped = os.path.join(grouped, "effects", "fire_fountain.fxeffect")

    def groups_after(*commands):
        # the first track is selected, and "mark" adds more to it
        args = [fxforge, grouped, "--headless", "--mute", "--frames", "3", "--select", "0"]
        for command in commands + ("save",):
            args += ["--cmd", command]
        subprocess.run(args, check=True, capture_output=True, timeout=90, env=env)
        with open(grouped) as f:
            return {g["name"]: sorted(g["tracks"]) for g in json.load(f).get("groups", [])}

    check(groups_after("mark 2", "group-marked") == {"Group 1": [1, 2]}, "the selected tracks become a group")
    check(groups_after("mark 3", "group-add Group 1") == {"Group 1": [1, 2, 3]}, "marked tracks join a group")
    check(groups_after("mark 3", "group-remove Group 1") == {"Group 1": [2]}, "and leave it")
    check(groups_after("mark 2", "group-remove Group 1") == {"Group 1": [2]},
          "but not so as to leave it empty")
    check(groups_after("group-marked", "undo") == {"Group 1": [2]}, "a group change is one undo step")
    check(groups_after("delete-group Group 1") == {}, "a group is deleted")

    # the same from the Groups button's menu. At 1440x900 the button is at
    # (165, 551) and the menu's lines are 24 apart from y 561: the groups,
    # "Group marked tracks", "Clear solo", then each group's changes
    def groups_after_menu(track, line):
        subprocess.run([fxforge, grouped, "--headless", "--mute", "--select", str(track), "--input",
                        "click 165 551; click 240 %d; key s ctrl" % (561 + 24 * line)],
                       check=True, capture_output=True, timeout=90, env=env)
        return groups_after()

    groups_after("group-marked")
    check(groups_after_menu(1, 3) == {"Group 1": [1, 2]}, "the menu adds the selected track to a group")
    check(groups_after_menu(1, 3) == {"Group 1": [1]}, "and takes it out again")
    check(groups_after_menu(0, 3) == {}, "and deletes the group, with no line to empty it first")

    # a window that dies
    editors[1].kill()
    editors[1].wait()
    left = call("editor_sessions")["sessions"]
    check(sorted(s["session"] for s in left) == sorted([a["session"], c["session"]]), "a closed window leaves the list")
    check(refusal("editor_state", **b) == "session_closed", "and its tools say session_closed")


editors, logs = [], []
try:
    main(editors, logs)
except BaseException:
    for path in logs:
        print("--- " + path)
        with open(path, errors="replace") as log:
            print(log.read()[-3000:])
    raise
finally:
    for editor in editors:
        if editor.poll() is None:
            editor.kill()
            editor.wait()
    shutil.rmtree(runtime, ignore_errors=True)
