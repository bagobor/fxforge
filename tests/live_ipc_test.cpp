// The channel between an editor and fxtool, both ends in one process.

#include <doctest/doctest.h>

#include "core/live_ipc.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#ifndef _WIN32
#include <sys/stat.h>
#endif

using namespace fx;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

// An empty folder per test. Short names: a socket's path has about 100 bytes.
std::string freshDir(const char* name)
{
	const fs::path dir = fs::temp_directory_path() / (std::string("fxl_") + name);
	fs::remove_all(dir);
	return dir.string();
}

std::optional<live::Request> wait(live::Server& server)
{
	for (int i = 0; i < 400; ++i) {
		if (auto r = server.poll()) return r;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	return std::nullopt;
}

} // namespace

TEST_CASE("a request reaches the server and the reply comes back")
{
	const std::string dir = freshDir("rt");
	live::Server server;
	std::string error;
	REQUIRE_MESSAGE(server.open(dir, "abc123", error), error);
	const auto found = live::findSessions(dir);
	REQUIRE(found.size() == 1);
	CHECK(found[0].session == "abc123");

	json reply;
	live::CallStatus status = live::CallStatus::Failed;
	std::string callError;
	std::thread client([&] { status = live::call(found[0], { { "method", "ping" } }, reply, 2000, callError); });
	auto request = wait(server);
	if (request) {
		CHECK(request->body()["method"] == "ping");
		request->reply({ { "ok", true }, { "text", std::string(200000, 'x') } });
	}
	client.join();
	REQUIRE(request);
	CHECK_MESSAGE(status == live::CallStatus::Ok, callError);
	CHECK(reply["ok"] == true);
	CHECK(reply["text"].get<std::string>().size() == 200000);
}

TEST_CASE("a client that gave up is never served")
{
	const std::string dir = freshDir("gu");
	live::Server server;
	std::string error;
	REQUIRE_MESSAGE(server.open(dir, "abc123", error), error);
	json reply;
	const auto found = live::findSessions(dir);
	REQUIRE(found.size() == 1);
	CHECK(live::call(found[0], { { "method", "apply" } }, reply, 50, error) == live::CallStatus::Busy);
	for (int i = 0; i < 5; ++i) CHECK_FALSE(server.poll());
}

TEST_CASE("a request nested too deeply is refused before the editor sees it")
{
	const std::string dir = freshDir("deep");
	live::Server server;
	std::string error;
	REQUIRE_MESSAGE(server.open(dir, "abc123", error), error);
	const auto found = live::findSessions(dir);
	REQUIRE(found.size() == 1);
	// copying a value recurses: tens of thousands of levels end the editor
	json deep = 1;
	for (int i = 0; i < 200; ++i) deep = json::array({ deep });

	json reply;
	live::CallStatus status = live::CallStatus::Failed;
	std::thread client([&] { status = live::call(found[0], { { "params", deep } }, reply, 2000, error); });
	bool seen = false;
	for (int i = 0; i < 100; ++i) {
		if (auto r = server.poll()) {
			seen = true;
			r->reply({ { "ok", true } });
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	client.join();
	CHECK_FALSE(seen);
	REQUIRE(status == live::CallStatus::Ok);
	CHECK(reply["error"]["code"] == "bad_request");
}

TEST_CASE("a large request reaches an editor that looks only now and then")
{
	const std::string dir = freshDir("big");
	live::Server server;
	std::string error;
	REQUIRE_MESSAGE(server.open(dir, "abc123", error), error);
	const auto found = live::findSessions(dir);
	REQUIRE(found.size() == 1);

	json reply;
	live::CallStatus status = live::CallStatus::Failed;
	std::thread client([&] { status = live::call(found[0], { { "text", std::string(900000, 'x') } }, reply, 4000, error); });
	size_t got = 0;
	// an idle window looks four times a second
	for (int i = 0; i < 20 && !got; ++i) {
		std::this_thread::sleep_for(std::chrono::milliseconds(250));
		if (auto r = server.poll()) {
			got = r->body()["text"].get<std::string>().size();
			r->reply({ { "ok", true } });
		}
	}
	client.join();
	CHECK(got == 900000);
	CHECK_MESSAGE(status == live::CallStatus::Ok, error);
}

TEST_CASE("a request too large to take says so")
{
	const std::string dir = freshDir("ovr");
	live::Server server;
	std::string error;
	REQUIRE_MESSAGE(server.open(dir, "abc123", error), error);
	const auto found = live::findSessions(dir);
	REQUIRE(found.size() == 1);

	json reply;
	live::CallStatus status = live::CallStatus::Failed;
	std::thread client([&] { status = live::call(found[0], { { "text", std::string(3 << 20, 'x') } }, reply, 4000, error); });
	client.join();
	CHECK_FALSE(server.poll());
	REQUIRE_MESSAGE(status == live::CallStatus::Ok, error);
	CHECK(reply["error"]["code"] == "bad_request");
	CHECK(reply["error"]["message"].get<std::string>().find("1 MiB") != std::string::npos);
}

TEST_CASE("calls abandoned while the editor was away do not shut out the next one")
{
	const std::string dir = freshDir("aw");
	live::Server server;
	std::string error;
	REQUIRE_MESSAGE(server.open(dir, "abc123", error), error);
	const auto found = live::findSessions(dir);
	REQUIRE(found.size() == 1);
	for (int i = 0; i < 100; ++i) {
		json reply;
		CHECK(live::call(found[0], { { "n", i } }, reply, 5, error) == live::CallStatus::Busy);
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(500));

	json reply;
	live::CallStatus status = live::CallStatus::Failed;
	std::thread client([&] { status = live::call(found[0], { { "n", "last" } }, reply, 3000, error); });
	auto request = wait(server);
	if (request) {
		CHECK(request->body()["n"] == "last");
		request->reply({ { "ok", true } });
	}
	client.join();
	REQUIRE(request);
	CHECK_MESSAGE(status == live::CallStatus::Ok, error);
}

TEST_CASE("an editor that does not answer is never taken for dead")
{
	const std::string dir = freshDir("bl");
	live::Server server;
	std::string error;
	REQUIRE_MESSAGE(server.open(dir, "abc123", error), error);
	const auto found = live::findSessions(dir);
	REQUIRE(found.size() == 1);
	// enough abandoned calls to fill the queue of connections
	for (int i = 0; i < 200; ++i) {
		json reply;
		CHECK(live::call(found[0], { { "method", "ping" } }, reply, 1, error) == live::CallStatus::Busy);
	}
	CHECK(live::findSessions(dir).size() == 1);
	CHECK(fs::exists(fs::symlink_status(found[0].path)));
}

TEST_CASE("a dead socket is not listed")
{
	const std::string dir = freshDir("dd");
	std::string error;
	live::Server server;
	REQUIRE_MESSAGE(server.open(dir, "abc123", error), error);
	auto found = live::findSessions(dir);
	REQUIRE(found.size() == 1);
	// the picture it took for a client lies beside the socket
	const fs::path picture = server.picturePath();
	std::ofstream(picture) << "png";
	server.abandon();
	// as left by a process that no longer runs
	const fs::path left = fs::path(dir) / "abc123.2000000000.sock";
	fs::rename(found[0].path, left);
	const fs::path leftPicture = fs::path(left).replace_extension(".png");
	fs::rename(picture, leftPicture);
	json reply;
	CHECK(live::call({ "abc123", left.string() }, { { "method", "ping" } }, reply, 200, error) == live::CallStatus::Gone);
	CHECK(live::findSessions(dir).empty());
	CHECK_FALSE(fs::exists(fs::symlink_status(left)));
	CHECK_FALSE(fs::exists(leftPicture));
}

TEST_CASE("closing a server takes its socket away")
{
	const std::string dir = freshDir("cl");
	std::string error;
	live::Server server;
	REQUIRE_MESSAGE(server.open(dir, "abc123", error), error);
	const auto found = live::findSessions(dir);
	REQUIRE(found.size() == 1);
	server.close();
	CHECK(live::findSessions(dir).empty());
	json reply;
	CHECK(live::call(found[0], { { "method", "ping" } }, reply, 200, error) == live::CallStatus::Gone);
}

#ifndef _WIN32
TEST_CASE("a server stops at once")
{
	const std::string dir = freshDir("st");
	// the stops alone are timed: a short sleep can run long on a shared machine
	std::chrono::steady_clock::duration stopping{};
	for (int i = 0; i < 10; ++i) {
		live::Server server;
		std::string error;
		REQUIRE_MESSAGE(server.open(dir, "abc123", error), error);
		std::this_thread::sleep_for(std::chrono::milliseconds(20));	// its thread is waiting now
		const auto began = std::chrono::steady_clock::now();
		server.close();
		stopping += std::chrono::steady_clock::now() - began;
	}
	// waiting out the thread's own timeout would make it about 1.8 s
	CHECK(stopping < std::chrono::seconds(1));
}

TEST_CASE("a runtime directory others can open is refused")
{
	const std::string dir = freshDir("pm");
	fs::create_directories(dir);
	::chmod(dir.c_str(), 0755);
	live::Server server;
	std::string error;
	CHECK_FALSE(server.open(dir, "abc123", error));
	CHECK(error.find(dir) != std::string::npos);

	::chmod(dir.c_str(), 0700);
	const std::string link = freshDir("ln");
	fs::create_directory_symlink(dir, link);
	CHECK_FALSE(server.open(link, "abc123", error));
}
#endif

TEST_CASE("a socket path too long says so")
{
	const std::string dir = freshDir("tl") + "/" + std::string(200, 'd');
	live::Server server;
	std::string error;
	CHECK_FALSE(server.open(dir, "abc123", error));
	CHECK(error.find("too long") != std::string::npos);
}

TEST_CASE("session ids are six hex digits")
{
	const std::string a = live::newSessionId(), b = live::newSessionId();
	CHECK(a.size() == 6);
	CHECK(a.find_first_not_of("0123456789abcdef") == std::string::npos);
	CHECK(a != b);
}
