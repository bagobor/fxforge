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

    # a window that dies
    editors[1].kill()
    editors[1].wait()
    left = call("editor_sessions")["sessions"]
    check([s["session"] for s in left] == [a["session"]], "a closed window leaves the list")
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
