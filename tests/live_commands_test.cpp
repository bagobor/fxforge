// A live session's requests, and the document edits under them. No GPU.

#include <doctest/doctest.h>

#include "core/serialize.h"
#include "editor/editor_state.h"
#include "editor/live_commands.h"

#include <filesystem>

using namespace fx;
using nlohmann::json;

namespace {

Document oneTrack()
{
	Effect e;
	e.addTrack(TrackType::Particles, "a");
	Document d;
	d.reset(std::move(e), "");
	return d;
}

} // namespace

TEST_CASE("apply is one undo step and one revision")
{
	Document d = oneTrack();
	const uint64_t r = d.revision();
	std::string error;
	REQUIRE(d.apply("two edits", [](Effect& e, std::string&) { e.tracks[0].start = 0.5f; e.name = "x"; return true; }, error));
	CHECK(d.revision() == r + 1);
	CHECK(d.undoLabel() == "two edits");
	REQUIRE(d.undo());
	CHECK(d.revision() == r + 2);
	CHECK(d.redoLabel() == "two edits");
	CHECK(d.effect.tracks[0].start == 0.f);
	CHECK(d.effect.name == "Untitled");
	CHECK_FALSE(d.canUndo());
}

TEST_CASE("a failed apply leaves nothing behind")
{
	Document d = oneTrack();
	const uint64_t r = d.revision();
	std::string error;
	CHECK_FALSE(d.apply("half", [](Effect& e, std::string& why) { e.name = "x"; why = "no"; return false; }, error));
	CHECK(error == "no");
	CHECK(d.effect.name == "Untitled");
	CHECK(d.revision() == r);
	CHECK_FALSE(d.canUndo());
}

TEST_CASE("an apply that changes nothing adds no step")
{
	Document d = oneTrack();
	const uint64_t r = d.revision();
	std::string error;
	REQUIRE(d.apply("nothing", [](Effect&, std::string&) { return true; }, error));
	CHECK(d.revision() == r);
	CHECK_FALSE(d.canUndo());
}

TEST_CASE("a hand edit not yet committed keeps its own step")
{
	Document d = oneTrack();
	std::string error;
	d.effect.name = "by hand";
	REQUIRE(d.apply("mcp", [](Effect& e, std::string&) { e.tracks[0].start = 0.5f; return true; }, error));
	REQUIRE(d.undo());
	CHECK(d.effect.name == "by hand");
	CHECK(d.effect.tracks[0].start == 0.f);
}

TEST_CASE("several tracks can be selected, the first of them for editing")
{
	Effect e;
	const uint32_t a = e.addTrack(TrackType::Particles, "a").id;
	const uint32_t b = e.addTrack(TrackType::Particles, "b").id;
	const uint32_t c = e.addTrack(TrackType::Particles, "c").id;
	Document d;
	d.reset(std::move(e), "");
	d.selectTracks({ b, c, b });
	CHECK(d.selected() == std::vector<uint32_t>{ b, c });
	d.toggleMark(a);
	CHECK(d.selected() == std::vector<uint32_t>{ b, c, a });
	d.toggleMark(b);
	CHECK(d.selected() == std::vector<uint32_t>{ c, a });
	d.effect.remove(a);
	d.refresh();
	CHECK(d.selected() == std::vector<uint32_t>{ c });
	d.select(b);
	CHECK(d.selected() == std::vector<uint32_t>{ b });
	d.selectTracks({});
	CHECK(d.selected().empty());
}

namespace {

struct FakeHost : LiveHost {
	Document d;
	float at = 0.f;
	bool going = false, busy = false, canSave = true, canDraw = true;
	int saves = 0, pictures = 0;
	std::vector<uint32_t> soloed;
	uint32_t a = 0, b = 0;
	bool keyboard = true, dragging = false;
	int ended = 0;

	FakeHost()
	{
		Effect e;
		a = e.addTrack(TrackType::Particles, "a").id;
		b = e.addTrack(TrackType::Particles, "b").id;
		d.reset(std::move(e), "");
	}
	Document& doc() override { return d; }
	std::string documentId() const override { return "D1"; }
	float time() const override { return at; }
	bool playing() const override { return going; }
	void seek(float t) override { at = t; going = false; }
	void setPlaying(bool on) override { going = on; }
	std::vector<uint32_t> viewSolo() const override { return soloed; }
	void setViewSolo(std::vector<uint32_t> ids) override { soloed = std::move(ids); }
	json camera() const override { return { { "yaw", 35 } }; }
	std::vector<CameraMove> moves;
	void moveCamera(const CameraMove& move) override { moves.push_back(move); }
	bool editing() const override { return busy || dragging; }
	bool focused() const override { return keyboard; }
	void endField() override
	{
		++ended;
		if (busy) d.effect.name = "typed";	// ending a field keeps its value
		busy = false;
	}
	bool save(std::string& error) override
	{
		if (!canSave) {
			error = "disk full";
			return false;
		}
		++saves;
		d.markSaved("/tmp/x.fxeffect");
		return true;
	}

	bool snapshot(std::string& image, uint32_t& width, uint32_t& height, std::string& error) override
	{
		if (!canDraw) {
			error = "the window is minimized";
			return false;
		}
		++pictures;
		image = "shot.png";
		width = 640;
		height = 360;
		return true;
	}

	json ask(const std::string& method, json params = json::object())
	{
		if (method != "hello" && !params.contains("document")) params["document"] = "D1";
		return handleLive(*this, "S1", { { "method", method }, { "params", params } });
	}
	json apply(json ops, uint64_t revision = 0, const std::string& label = "mcp")
	{
		return ask("apply", { { "expectedRevision", revision ? revision : d.revision() }, { "undoLabel", label }, { "ops", ops } });
	}
};

json setStart(uint32_t track, float value)
{
	return { { "op", "set" }, { "trackId", track }, { "id", "track.start" }, { "value", value } };
}

std::string code(const json& reply) { return reply["ok"] == true ? "ok" : reply["error"]["code"].get<std::string>(); }

} // namespace

TEST_CASE("hello and state describe the open document")
{
	FakeHost h;
	const json hello = h.ask("hello");
	REQUIRE(code(hello) == "ok");
	CHECK(hello["result"]["session"] == "S1");
	CHECK(hello["result"]["document"] == "D1");
	CHECK(hello["result"]["name"] == "Untitled");
	CHECK(hello["result"]["dirty"] == false);
	CHECK(hello["result"]["revision"] == 1);
	const json state = h.ask("state")["result"];
	CHECK(state["frame"].is_null());
	CHECK(state["viewMode"] == "effect");
	CHECK(state["camera"]["yaw"] == 35);
	REQUIRE(state["tracks"].size() == 2);
	CHECK(state["tracks"][0]["id"] == h.a);
	CHECK(state["selected"] == json::array({ h.a }));
}

TEST_CASE("A2: a stale revision conflicts and the hand edit stays")
{
	FakeHost h;
	const uint64_t r = h.ask("state")["result"]["revision"];
	h.d.effect.name = "by hand";
	const json reply = h.apply(json::array({ setStart(h.a, 0.5f) }), r);
	CHECK(code(reply) == "revision_conflict");
	CHECK(reply["error"]["revision"] == r + 1);
	CHECK(h.d.effect.name == "by hand");
	CHECK(h.d.effect.find(h.a)->start == 0.f);
}

TEST_CASE("A2: one bad ID rolls back the batch")
{
	FakeHost h;
	const uint64_t r = h.d.revision();
	const json reply = h.apply(json::array({ setStart(h.a, 0.5f), setStart(999, 1.f) }));
	CHECK(code(reply) == "invalid_op");
	const std::string message = reply["error"]["message"];
	CHECK(message.find("op 2") != std::string::npos);
	CHECK(message.find("999") != std::string::npos);
	CHECK(h.d.effect.find(h.a)->start == 0.f);
	CHECK(h.d.revision() == r);
	// an unknown property and a misspelled key are refused as well
	CHECK(code(h.apply(json::array({ { { "op", "set" }, { "trackId", h.a }, { "id", "track.bogus" }, { "value", 1 } } }))) == "invalid_op");
	CHECK(code(h.apply(json::array({ { { "op", "set" }, { "track", h.a }, { "id", "effect.name" }, { "value", "y" } } }))) == "invalid_op");
	CHECK(h.d.effect.name == "Untitled");
}

TEST_CASE("apply, undo and redo through the same history")
{
	FakeHost h;
	h.seek(1.25f);
	const json reply = h.apply(json::array({ setStart(h.a, 0.5f) }), 0, "Narrow right flame");
	REQUIRE(code(reply) == "ok");
	CHECK(reply["result"]["revision"] == 2);
	CHECK(reply["result"]["applied"] == 1);
	CHECK(reply["result"]["values"][0]["value"] == 0.5);
	CHECK(h.time() == 1.25f);

	const json undone = h.ask("action", { { "action", "undo" } });
	REQUIRE(code(undone) == "ok");
	CHECK(undone["result"]["label"] == "Narrow right flame");
	CHECK(h.d.effect.find(h.a)->start == 0.f);
	REQUIRE(code(h.ask("action", { { "action", "redo" } })) == "ok");
	CHECK(h.d.effect.find(h.a)->start == 0.5f);
	CHECK(code(h.ask("action", { { "action", "redo" } })) == "invalid_op");
	CHECK(code(h.ask("action", { { "action", "undo" }, { "expectedRevision", 1 } })) == "revision_conflict");
}

TEST_CASE("an apply builds a track under a name of its own")
{
	FakeHost h;
	const json reply = h.apply({
		{ { "op", "track.add" }, { "type", "particles" }, { "simulation", "fluid" }, { "name", "pour" }, { "start", 0.5 }, { "end", 2 }, { "as", "pour" } },
		{ { "op", "set" }, { "trackId", "pour" }, { "id", "track.fadeIn" }, { "value", 0.25 } },
		{ { "op", "track.move" }, { "trackId", "pour" }, { "to", 0 } },
		{ { "op", "track.duplicate" }, { "trackId", h.a }, { "name", "a2" }, { "as", "copy" } },
		{ { "op", "group.set" }, { "name", "new" }, { "trackIds", { "pour", "copy", h.b } } } });
	REQUIRE(code(reply) == "ok");
	const json added = reply["result"]["added"];
	REQUIRE(added.size() == 2);
	CHECK(added[0]["as"] == "pour");
	CHECK(added[1]["name"] == "a2");
	const Effect& e = h.d.effect;
	REQUIRE(e.tracks.size() == 4);
	CHECK(e.tracks[0].id == added[0]["id"].get<uint32_t>());
	CHECK(e.tracks[0].fadeIn == 0.25f);
	CHECK(e.tracks[0].start == 0.5f);
	CHECK((e.tracks[0].as<ParticleTrackData>()->emitter.simulation == ParticleSimulation::Fluid));
	CHECK(e.tracks[2].name == "a2");	// right after the one it copies
	REQUIRE(e.findGroup("new"));
	CHECK(e.findGroup("new")->tracks.size() == 3);
	// one step of the history, whatever the number of ops
	REQUIRE(code(h.ask("action", { { "action", "undo" } })) == "ok");
	CHECK(h.d.effect.tracks.size() == 2);
	CHECK(h.d.effect.groups.empty());
}

TEST_CASE("removing a track takes it out of the selection, its groups and the answer")
{
	FakeHost h;
	h.d.selectTracks({ h.a, h.b });
	REQUIRE(code(h.apply({ { { "op", "group.set" }, { "name", "both" }, { "trackIds", { h.a, h.b } } } })) == "ok");
	const json reply = h.apply({ setStart(h.a, 0.5f), { { "op", "track.remove" }, { "trackId", h.a } },
		{ { "op", "track.add" }, { "type", "decal" }, { "as", "x" } }, { { "op", "track.remove" }, { "trackId", "x" } } });
	REQUIRE(code(reply) == "ok");
	CHECK(reply["result"]["values"].empty());
	CHECK(!reply["result"].contains("added"));
	CHECK(h.d.selected() == std::vector<uint32_t>{ h.b });
	CHECK(h.d.effect.findGroup("both")->tracks == std::vector<uint32_t>{ h.b });
}

TEST_CASE("stages and events are replaced, in time order, and state shows them")
{
	FakeHost h;
	const json reply = h.apply({
		{ { "op", "stages.set" }, { "stages", { { { "name", "end" }, { "start", 2 } }, { { "name", "hold" }, { "start", 0 }, { "loop", true } } } } },
		{ { "op", "track.add" }, { "type", "events" }, { "name", "cues" }, { "as", "cues" } },
		{ { "op", "events.set" }, { "trackId", "cues" },
			{ "events", { { { "time", 1 }, { "name", "hit" }, { "payload", "big" } }, { { "time", 0.5 }, { "name", "whoosh" } } } } } });
	REQUIRE(code(reply) == "ok");
	const json state = h.ask("state")["result"];
	CHECK(state["durationS"] == h.d.effect.duration);
	REQUIRE(state["stages"].size() == 2);
	CHECK(state["stages"][0]["name"] == "hold");
	CHECK(state["stages"][0]["loop"] == true);
	CHECK(state["stages"][1]["start"] == 2.0);
	const json events = state["tracks"].back()["events"];
	REQUIRE(events.size() == 2);
	CHECK(events[0]["name"] == "whoosh");
	CHECK(events[1]["payload"] == "big");
	CHECK(!state["tracks"][0].contains("events"));
}

TEST_CASE("parameters are set in one call with the track they act on")
{
	FakeHost h;
	const json link = { { "trackId", "x" }, { "property", "track.tint" } };
	const json made = { { "op", "track.add" }, { "type", "decal" }, { "as", "x" } };
	REQUIRE(code(h.apply({ made, { { "op", "parameters.set" },
		{ "parameters", { { { "name", "team" }, { "color", { 1, 0, 0 } }, { "links", { link } } } } } } })) == "ok");
	const json shown = h.ask("state")["result"]["parameters"];
	REQUIRE(shown.size() == 1);
	CHECK(shown[0]["links"][0]["trackId"] == h.d.effect.tracks.back().id);
	CHECK(code(h.apply({ { { "op", "parameters.set" }, { "parameters", { { { "name", "a" }, { "colour", 1 } } } } } })) == "invalid_op");
	CHECK(h.d.effect.parameters.size() == 1);
}

TEST_CASE("a bad structural op refuses the whole call")
{
	FakeHost h;
	const Effect before = h.d.effect;
	const json add = { { "op", "track.add" }, { "type", "decal" }, { "as", "x" } };
	for (const json& bad : std::vector<json>{
			{ { "op", "track.add" }, { "type", "baked" } },
			{ { "op", "track.add" } },
			{ { "op", "track.add" }, { "type", "mesh" }, { "simulation", "fluid" } },
			{ { "op", "track.add" }, { "type", "mesh" }, { "start", 2 }, { "end", 1 } },
			{ { "op", "track.add" }, { "type", "mesh" }, { "colour", "red" } },
			add,	// the name is taken
			{ { "op", "track.remove" } },
			{ { "op", "track.remove" }, { "trackId", "y" } },
			{ { "op", "track.remove" }, { "trackId", 99 } },
			{ { "op", "track.move" }, { "trackId", "x" }, { "to", 3 } },
			{ { "op", "track.move" }, { "trackId", "x" } },
			{ { "op", "stages.set" } },
			{ { "op", "stages.set" }, { "stages", { 5 } } },
			{ { "op", "stages.set" }, { "stages", { { { "name", "a" }, { "start", 1e39 } } } } },
			{ { "op", "stages.set" }, { "stages", { { { "name", "a" }, { "start", 0 }, { "lop", true } } } } },
			{ { "op", "events.set" }, { "trackId", h.a }, { "events", json::array() } },
			{ { "op", "group.set" }, { "name", "g" }, { "trackIds", 5 } } }) {
		CAPTURE(bad.dump());
		CHECK(code(h.apply({ add, bad })) == "invalid_op");
		CHECK(h.d.effect == before);
	}
}

TEST_CASE("hello gives the file's full path, whatever folder the editor started in")
{
	FakeHost h;
	CHECK(h.ask("hello")["result"]["path"] == "");
	h.d.markSaved("some/effect.fxeffect");
	const std::filesystem::path path = h.ask("hello")["result"]["path"].get<std::string>();
	CHECK(path.is_absolute());
	CHECK(path.filename() == "effect.fxeffect");
	CHECK(path.parent_path().filename() == "some");
}

TEST_CASE("capture returns a picture with the time, revision and camera it shows")
{
	FakeHost h;
	h.at = 1.5f;
	h.busy = true;	// looking is no edit: a drag does not stop it
	const json shot = h.ask("capture");
	REQUIRE(code(shot) == "ok");
	CHECK(shot["result"] == json{ { "image", "shot.png" }, { "width", 640 }, { "height", 360 }, { "timeS", 1.5 },
		{ "revision", h.d.revision() }, { "camera", { { "yaw", 35 } } } });
	CHECK(code(h.ask("capture", { { "document", "D2" } })) == "document_unavailable");
	CHECK(code(h.ask("capture", { { "width", 100 } })) == "bad_request");
	CHECK(h.pictures == 1);
	h.canDraw = false;
	const json refused = h.ask("capture");
	CHECK(code(refused) == "capture_unavailable");
	CHECK(refused["error"]["message"] == "the window is minimized");
}

TEST_CASE("save goes to the document's own file, only when asked")
{
	FakeHost h;
	CHECK(code(h.ask("action", { { "action", "save" } })) == "no_path");
	h.d.markSaved("/tmp/x.fxeffect");
	REQUIRE(code(h.apply(json::array({ setStart(h.a, 0.5f) }))) == "ok");
	CHECK(h.saves == 0);
	const json saved = h.ask("action", { { "action", "save" } });
	REQUIRE(code(saved) == "ok");
	CHECK(h.saves == 1);
	CHECK(saved["result"]["dirty"] == false);
	h.canSave = false;
	CHECK(code(h.ask("action", { { "action", "save" } })) == "save_failed");
}

TEST_CASE("solo a group, then clear it")
{
	FakeHost h;
	REQUIRE(code(h.apply(json::array({ { { "op", "group.set" }, { "name", "Smoke" }, { "trackIds", { h.a } } } }))) == "ok");
	const std::string before = saveEffectString(h.d.effect);
	json reply = h.ask("view", { { "solo", { { "group", "Smoke" } } } });
	REQUIRE(code(reply) == "ok");
	CHECK(reply["result"]["solo"] == json::array({ h.a }));
	CHECK(reply["result"]["groups"][0]["name"] == "Smoke");
	reply = h.ask("view", { { "solo", nullptr } });
	CHECK(reply["result"]["solo"] == json::array());
	CHECK(saveEffectString(h.d.effect) == before);
	CHECK(code(h.ask("view", { { "solo", { { "group", "Fire" } } } })) == "invalid_op");
	CHECK(code(h.apply(json::array({ { { "op", "group.remove" }, { "name", "Smoke" } } }))) == "ok");
	CHECK(h.d.effect.groups.empty());
}

TEST_CASE("view selects, seeks, plays and pauses")
{
	FakeHost h;
	const json reply = h.ask("view", { { "select", { h.b, h.a } }, { "timeS", 2.29 }, { "play", true } });
	REQUIRE(code(reply) == "ok");
	CHECK(reply["result"]["selected"] == json::array({ h.b, h.a }));
	CHECK(reply["result"]["timeS"].get<double>() == doctest::Approx(2.29));
	CHECK(reply["result"]["playing"] == true);
	CHECK(h.ask("view", { { "pause", true } })["result"]["playing"] == false);
}

TEST_CASE("a bad view command changes nothing")
{
	FakeHost h;
	CHECK(code(h.ask("view", { { "timeS", 1.0 }, { "select", { 999 } } })) == "invalid_op");
	CHECK(h.time() == 0.f);
	CHECK(code(h.ask("view", { { "timeS", 1.0 }, { "zoom", 2 } })) == "bad_request");
	CHECK(h.time() == 0.f);
	CHECK(code(h.ask("view", { { "play", true }, { "pause", true } })) == "bad_request");
}

TEST_CASE("frame has no reference yet")
{
	FakeHost h;
	CHECK(code(h.ask("view", { { "frame", 55 } })) == "no_reference");
}

TEST_CASE("a busy editor takes no edits")
{
	FakeHost h;
	const uint64_t r = h.d.revision();
	h.busy = true;
	h.d.effect.name = "half typed";
	CHECK(code(h.apply(json::array({ setStart(h.a, 0.5f) }), r)) == "editor_busy");
	CHECK(code(h.ask("action", { { "action", "undo" } })) == "editor_busy");
	CHECK(code(h.ask("view", { { "timeS", 1.0 } })) == "editor_busy");
	CHECK(code(h.ask("state")) == "ok");
	CHECK(h.d.revision() == r);
}

TEST_CASE("a field left open in a window the user has left is ended before a change")
{
	FakeHost h;
	const uint64_t r = h.d.revision();
	h.busy = true;
	h.keyboard = false;	// the user typed, then went to talk to the agent
	CHECK(code(h.ask("state")) == "ok");
	CHECK(code(h.ask("capture")) == "ok");
	CHECK(h.ended == 0);	// looking leaves it open

	// the value they typed is theirs: an edit made before reading it conflicts
	CHECK(code(h.apply(json::array({ setStart(h.a, 0.5f) }), r)) == "revision_conflict");
	CHECK(h.ended == 1);
	CHECK(h.d.effect.name == "typed");
	CHECK(code(h.apply(json::array({ setStart(h.a, 0.5f) }))) == "ok");

	// a drag does not end by being looked away from
	h.dragging = true;
	CHECK(code(h.ask("view", { { "timeS", 1.0 } })) == "editor_busy");
}

TEST_CASE("an undo label is a short line of text")
{
	FakeHost h;
	const json ops = json::array({ setStart(h.a, 0.5f) });
	CHECK(code(h.apply(ops, 0, std::string(101, 'x'))) == "bad_request");
	CHECK(code(h.apply(ops, 0, "two\nlines")) == "bad_request");
	CHECK(code(h.apply(ops, 0, std::string("\x1b[2J"))) == "bad_request");
	CHECK(h.d.effect.find(h.a)->start == 0.f);
	// a hundred characters, however many bytes they take
	std::string cyrillic;
	for (int i = 0; i < 100; ++i) cyrillic += "\u0434";
	CHECK(code(h.apply(ops, 0, cyrillic)) == "ok");
}

TEST_CASE("view moves the camera, the parts named and no others")
{
	FakeHost h;
	const uint64_t r = h.d.revision();
	REQUIRE(code(h.ask("view", { { "camera", { { "yaw", 90 }, { "target", { 1, 2, 3 } } } } })) == "ok");
	REQUIRE(h.moves.size() == 1);
	CHECK(h.moves[0].yaw == 90.f);
	CHECK(h.moves[0].target == std::array<float, 3>{ 1.f, 2.f, 3.f });
	CHECK_FALSE(h.moves[0].pitch);
	CHECK_FALSE(h.moves[0].distance);
	CHECK(h.d.revision() == r);	// the view is not the effect

	for (const json& bad : { json(5), json{ { "fov", 30 } }, json{ { "yaw", "left" } }, json{ { "yaw", 1e39 } },
			json{ { "distance", 0 } }, json{ { "target", { 1, 2 } } }, json{ { "target", { 1, 2, "z" } } } }) {
		CAPTURE(bad.dump());
		CHECK(code(h.ask("view", { { "camera", bad }, { "timeS", 1.0 } })) == "bad_request");
	}
	CHECK(h.moves.size() == 1);
	CHECK(h.at == 0.f);	// and nothing else of a refused request happened
}

TEST_CASE("an old document id is unavailable")
{
	FakeHost h;
	CHECK(code(h.ask("state", { { "document", "D0" } })) == "document_unavailable");
}

TEST_CASE("a malformed request gets an answer, not a crash")
{
	FakeHost h;
	CHECK(code(handleLive(h, "S1", json::object())) == "bad_request");
	CHECK(code(handleLive(h, "S1", { { "method", 5 } })) == "bad_request");
	CHECK(code(handleLive(h, "S1", { { "method", "state" } })) == "bad_request");
	CHECK(code(h.ask("nothing")) == "bad_request");
	CHECK(code(h.ask("apply", { { "ops", json::array() } })) == "bad_request");
	CHECK(code(h.apply(json::array())) == "bad_request");
	CHECK(code(h.apply(json::array({ 5 }))) == "invalid_op");
	CHECK(code(h.apply(json::array({ { { "op", "group.set" }, { "name", 3 }, { "trackIds", { h.a } } } }))) == "invalid_op");
	CHECK(code(h.apply(json::array({ setStart(h.a, 0.5f) }), 0, "")) == "bad_request");
}
