#pragma once

// The channel between an open editor and fxtool: a local (AF_UNIX) socket for
// each editor window, in a directory only the user can open. One JSON line
// each way, one request per connection. A thread of the server's own takes the
// requests in as they come and wakes the editor, which answers them from its
// main loop: that thread touches the sockets and nothing of the editor's.

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fx::live {

/// Where the sockets are: $FXFORGE_RUNTIME_DIR, else /tmp/fxforge-<uid>, or
/// %LOCALAPPDATA%\fxforge\run on Windows. Not $TMPDIR: an agent's shell may
/// have another one than the editor's.
std::string runtimeDir();

/// Six random hex digits, to tell one editor window from another.
std::string newSessionId();

/// One request, waiting for its reply. Dropping it hangs up.
class Request {
public:
	Request(intptr_t socket, nlohmann::json body);
	Request(Request&& other) noexcept;
	Request& operator=(Request&& other) noexcept;
	~Request();

	const nlohmann::json& body() const { return m_body; }
	/// Sends the reply and hangs up. A client that does not read is given a
	/// second, then left.
	void reply(const nlohmann::json& message);

private:
	friend class Server;
	void hangUp();
	/// The client has hung up.
	bool gone() const;

	intptr_t m_socket;
	nlohmann::json m_body;
};

class Server {
public:
	Server();
	~Server();
	Server(const Server&) = delete;
	Server& operator=(const Server&) = delete;

	/// Listens at <dir>/<session>.<process id>.sock, making `dir` if needed.
	/// False, with `error`, for a directory that is not the user's alone.
	/// `wake` is called, on the server's thread, as each request comes in.
	bool open(const std::string& dir, const std::string& session, std::string& error, std::function<void()> wake = {});
	/// The next whole request, or none. Never blocks. A request whose client
	/// has hung up meanwhile is dropped: it must not run late.
	std::optional<Request> poll();
	/// Waits until a request is in, at most `timeout`; true when one is. A
	/// server that is not listening only waits.
	bool wait(std::chrono::milliseconds timeout);
	/// Where the editor puts a picture for a client: beside the socket, and
	/// removed with it.
	std::string picturePath() const;
	/// Stops listening and removes the socket.
	void close();
	/// Stops listening and leaves the socket file, as a crash would.
	void abandon();

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

struct SessionAddress {
	std::string session, path;
};

/// The editors listening in `dir`. Removes the sockets of processes that are
/// gone.
std::vector<SessionAddress> findSessions(const std::string& dir);

enum class CallStatus {
	Ok,
	Gone,	///< that editor no longer listens
	Busy,	///< it is there and did not answer in time
	Failed,
};

/// Sends one request and waits for the reply.
CallStatus call(const SessionAddress& address, const nlohmann::json& request, nlohmann::json& reply, int timeoutMs,
	std::string& error);

} // namespace fx::live
