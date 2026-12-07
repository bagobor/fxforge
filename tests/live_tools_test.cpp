// fxtool's tools for an open editor, against a window served from a thread.

#include <doctest/doctest.h>

#include "core/live_ipc.h"
#include "editor/live_commands.h"
#include "tool/tools.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

using namespace fx;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

void setRuntimeDir(const std::string& dir)
{
#ifdef _WIN32
	_putenv_s("FXFORGE_RUNTIME_DIR", dir.c_str());
#else
	if (dir.empty()) unsetenv("FXFORGE_RUNTIME_DIR");
	else setenv("FXFORGE_RUNTIME_DIR", dir.c_str(), 1);
#endif
}

/// Sockets and files of one test, away from any editor the user has open.
struct Scratch {
	fs::path sockets, files;
	explicit Scratch(const char* name)
		: sockets(fs::temp_directory_path() / (std::string("fxt_") + name))
		, files(fs::temp_directory_path() / (std::string("fxt_") + name + "_files"))
	{
		fs::remove_all(sockets);
		fs::remove_all(files);
		fs::create_directories(files);
		setRuntimeDir(sockets.string());
	}
	~Scratch() { setRuntimeDir(""); }
	std::string effect(const char* name) const
	{
		const fs::path to = files / name;
		fs::copy_file(fs::path(FXFORGE_SAMPLES_DIR) / "effects" / "arcane_burst.fxeffect", to,
			fs::copy_options::overwrite_existing);
		return to.string();
	}
};

/// An editor window with no window: a document answering on its own thread.
struct Window : LiveHost {
	Document d;
	live::Server server;
	std::string session;
	std::vector<uint32_t> solo;
	std::atomic<bool> stop{ false };
	std::thread thread;

	Window(const Scratch& scratch, const std::string& id, const std::string& file) : session(id)
	{
		std::string error;
		REQUIRE_MESSAGE(d.load(file, error), error);
		REQUIRE_MESSAGE(server.open(scratch.sockets.string(), session, error), error);
		thread = std::thread([this] {
			while (!stop) {
				if (auto request = server.poll())
					request->reply(handleLive(*this, session, request->body()));
				else
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
			}
		});
	}
	~Window()
	{
		stop = true;
		if (thread.joinable()) thread.join();
	}
	Document& doc() override { return d; }
	std::string documentId() const override { return "D1"; }
	float time() const override { return 0.f; }
	bool playing() const override { return false; }
	void seek(float) override {}
	void setPlaying(bool) override {}
	std::vector<uint32_t> viewSolo() const override { return solo; }
	void setViewSolo(std::vector<uint32_t> ids) override { solo = std::move(ids); }
	json camera() const override { return json::object(); }
	bool editing() const override { return false; }
	bool focused() const override { return true; }
	void moveCamera(const CameraMove&) override {}
	void endField() override {}
	bool save(std::string&) override { return true; }
	bool snapshot(std::string& image, uint32_t& width, uint32_t& height, std::string&) override
	{
		image = "shot.png";
		width = 4;
		height = 2;
		return true;
	}
};

json run(const char* name, const json& args)
{
	const tool::Tool* t = tool::findTool(name);
	REQUIRE_MESSAGE(t, name);
	return t->run(args, tool::Context{});
}

/// The error a refused call carries, as the client reads it.
json refusal(const char* name, const json& args)
{
	try {
		run(name, args);
	} catch (const tool::ToolError& e) {
		return json::parse(e.what(), nullptr, false);
	}
	return nullptr;
}

json oneEdit(const std::string& file)
{
	return { { "path", file }, { "edits", { { { "track", "sparks" }, { "id", "emitter.rate" }, { "value", 5 } } } } };
}

} // namespace

TEST_CASE("the editor tools reach an open window")
{
	const Scratch scratch("reach");
	Window window(scratch, "abc123", scratch.effect("open.fxeffect"));

	const json sessions = run("editor_sessions", json::object())["sessions"];
	REQUIRE(sessions.size() == 1);
	CHECK(sessions[0]["session"] == "abc123");
	CHECK(sessions[0]["document"] == "D1");

	const json at = { { "session", "abc123" }, { "document", "D1" } };
	const json state = run("editor_state", at);
	CHECK(state["tracks"].size() > 3);

	json edit = at;
	edit["expectedRevision"] = state["revision"];
	edit["undoLabel"] = "from a test";
	edit["ops"] = { { { "op", "set" }, { "trackId", 1 }, { "id", "track.fadeIn" }, { "value", 0.5 } } };
	const json applied = run("editor_apply", edit);
	CHECK(applied["revision"] == state["revision"].get<int>() + 1);

	const json stale = refusal("editor_apply", edit);
	CHECK(stale["code"] == "revision_conflict");
	CHECK(stale["revision"] == applied["revision"]);

	json solo = at;
	solo["solo"] = { { "trackIds", { 1 } } };
	CHECK(run("editor_view", solo)["solo"] == json::array({ 1 }));
	json undo = at;
	undo["action"] = "undo";
	CHECK(run("editor_action", undo)["label"] == "from a test");
	CHECK(run("editor_capture", at)["image"] == "shot.png");
}

TEST_CASE("no window, and a window that does not answer")
{
	const Scratch scratch("silent");
	CHECK(run("editor_sessions", json::object())["sessions"] == json::array());
	CHECK(refusal("editor_state", { { "session", "nosuch" }, { "document", "D1" } })["code"] == "session_closed");

	live::Server silent;	// listens, and is never polled: a dialog is up, say
	std::string error;
	REQUIRE_MESSAGE(silent.open(scratch.sockets.string(), "feedbe", error), error);
	const json sessions = run("editor_sessions", json::object())["sessions"];
	REQUIRE(sessions.size() == 1);
	CHECK(sessions[0] == json{ { "session", "feedbe" }, { "busy", true } });
}

TEST_CASE("a file tool says the effect is open in a window")
{
	const Scratch scratch("open");
	const std::string file = scratch.effect("open.fxeffect");
	Window window(scratch, "c0ffee", file);

	const json out = run("set_properties", oneEdit(file));
	REQUIRE(out.contains("openInEditor"));
	CHECK(out["openInEditor"]["session"] == "c0ffee");
	CHECK(out["openInEditor"]["dirty"] == false);
	CHECK(out["openInEditor"]["note"].get<std::string>().find("overwrites") != std::string::npos);

	// the same file by another spelling
	const std::string other = (scratch.files / "." / "open.fxeffect").string();
	CHECK(run("set_properties", oneEdit(other)).contains("openInEditor"));

	CHECK_FALSE(run("set_properties", oneEdit(scratch.effect("closed.fxeffect"))).contains("openInEditor"));
}
