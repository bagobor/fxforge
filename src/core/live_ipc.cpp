#include "core/live_ipc.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <random>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <afunix.h>
#include <windows.h>
#include <aclapi.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using nlohmann::json;

namespace fx::live {

namespace {

constexpr size_t kMaxRequest = 1 << 20;
constexpr size_t kMaxReply = 16 << 20;
/// A client that has not finished its line by then is dropped.
constexpr auto kLineTimeout = std::chrono::seconds(5);
constexpr int kReplyTimeoutMs = 1000;
/// A request nests a few levels. One nested tens of thousands deep ends the
/// program that copies it, since copying recurses.
constexpr int kMaxDepth = 64;
/// Connections held at once; past this they wait in the system's queue.
constexpr size_t kMaxClients = 64;
/// How often the server's thread looks up from its sockets.
constexpr int kListenWaitMs = 200;

using Clock = std::chrono::steady_clock;

#ifdef _WIN32

using Socket = SOCKET;
const Socket kNoSocket = INVALID_SOCKET;

void startSockets()
{
	static const bool started = [] {
		WSADATA data;
		return WSAStartup(MAKEWORD(2, 2), &data) == 0;
	}();
	(void)started;
}
void closeSocket(Socket s) { closesocket(s); }
bool wouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
long processId() { return long(GetCurrentProcessId()); }
bool processRuns(long pid)
{
	const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
	if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
	DWORD code = 0;
	const bool runs = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
	CloseHandle(h);
	return runs;
}
void setNonBlocking(Socket s)
{
	u_long on = 1;
	ioctlsocket(s, FIONBIO, &on);
}
/// Waits until the socket can be read (or written), at most `ms`.
bool ready(Socket s, bool toWrite, int ms)
{
	WSAPOLLFD fd{ s, short(toWrite ? POLLWRNORM : POLLRDNORM), 0 };
	return WSAPoll(&fd, 1, ms) > 0;
}
constexpr int kSendFlags = 0;

/// This process's user, and the owner its new files get (Administrators when
/// elevated).
struct Me {
	alignas(TOKEN_USER) unsigned char user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
	alignas(TOKEN_OWNER) unsigned char creator[sizeof(TOKEN_OWNER) + SECURITY_MAX_SID_SIZE];

	bool load()
	{
		HANDLE token = nullptr;
		if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
			return false;
		DWORD size = 0;
		const bool known = GetTokenInformation(token, TokenUser, user, sizeof(user), &size)
			&& GetTokenInformation(token, TokenOwner, creator, sizeof(creator), &size);
		CloseHandle(token);
		return known;
	}
	PSID userSid() { return reinterpret_cast<TOKEN_USER*>(user)->User.Sid; }
	PSID creatorSid() { return reinterpret_cast<TOKEN_OWNER*>(creator)->Owner; }
};

/// Leaves a folder just made to this user and the system alone.
void lockToUser(std::wstring path)
{
	Me me;
	unsigned char localSystem[SECURITY_MAX_SID_SIZE];
	DWORD systemSize = sizeof(localSystem);
	if (!me.load() || !CreateWellKnownSid(WinLocalSystemSid, nullptr, localSystem, &systemSize))
		return;
	EXPLICIT_ACCESS_W access[2] = {};
	const PSID who[2] = { me.userSid(), localSystem };
	for (int i = 0; i < 2; ++i) {
		access[i].grfAccessPermissions = GENERIC_ALL;
		access[i].grfAccessMode = SET_ACCESS;
		access[i].grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
		access[i].Trustee.TrusteeForm = TRUSTEE_IS_SID;
		access[i].Trustee.ptstrName = reinterpret_cast<LPWSTR>(who[i]);
	}
	PACL acl = nullptr;
	if (SetEntriesInAclW(2, access, nullptr, &acl) != ERROR_SUCCESS)
		return;
	// protected: nothing inherited from the folders above
	SetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
		nullptr, nullptr, acl, nullptr);
	LocalFree(acl);
}

/// Whether `dir` is this user's and grants nothing to anyone else but the
/// system and the administrators, who could take it anyway. Changes nothing:
/// the folder may be one that is used for other things too.
bool closedToOthers(const std::string& dir)
{
	const std::wstring path = fs::path(dir).wstring();
	const DWORD attributes = GetFileAttributesW(path.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)
		|| (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
		return false;
	Me me;
	if (!me.load())
		return false;

	PSID owner = nullptr;
	PACL dacl = nullptr;
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner,
			nullptr, &dacl, nullptr, &descriptor) != ERROR_SUCCESS)
		return false;
	// no list at all lets everyone in
	bool closed = (EqualSid(owner, me.userSid()) || EqualSid(owner, me.creatorSid())) && dacl != nullptr;
	for (DWORD i = 0; closed && i < dacl->AceCount; ++i) {
		void* entry = nullptr;
		if (!GetAce(dacl, i, &entry)) {
			closed = false;
			break;
		}
		const BYTE type = static_cast<ACE_HEADER*>(entry)->AceType;
		if (type == ACCESS_DENIED_ACE_TYPE)
			continue;
		if (type != ACCESS_ALLOWED_ACE_TYPE) {
			closed = false;
			break;
		}
		const PSID who = &static_cast<ACCESS_ALLOWED_ACE*>(entry)->SidStart;
		closed = EqualSid(who, me.userSid()) || EqualSid(who, me.creatorSid()) || IsWellKnownSid(who, WinLocalSystemSid)
			|| IsWellKnownSid(who, WinBuiltinAdministratorsSid) || IsWellKnownSid(who, WinCreatorOwnerSid)
			|| IsWellKnownSid(who, WinCreatorOwnerRightsSid);
	}
	LocalFree(descriptor);
	return closed;
}

#else

using Socket = int;
const Socket kNoSocket = -1;

void startSockets() {}
void closeSocket(Socket s) { ::close(s); }
bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
long processId() { return long(::getpid()); }
bool processRuns(long pid) { return ::kill(pid_t(pid), 0) == 0 || errno == EPERM; }
void setNonBlocking(Socket s)
{
	::fcntl(s, F_SETFL, ::fcntl(s, F_GETFL, 0) | O_NONBLOCK);
	::fcntl(s, F_SETFD, FD_CLOEXEC);	// not for the programs the editor starts
#ifdef SO_NOSIGPIPE
	const int on = 1;
	::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
}
bool ready(Socket s, bool toWrite, int ms)
{
	pollfd fd{ s, short(toWrite ? POLLOUT : POLLIN), 0 };
	return ::poll(&fd, 1, ms) > 0;
}
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

#endif

Socket newSocket()
{
	startSockets();
	const Socket s = ::socket(AF_UNIX, SOCK_STREAM, 0);
	if (s != kNoSocket) setNonBlocking(s);
	return s;
}

bool addressOf(const std::string& path, sockaddr_un& out, std::string& error)
{
	std::memset(&out, 0, sizeof(out));
	out.sun_family = AF_UNIX;
	if (path.size() >= sizeof(out.sun_path)) {
		error = "socket path too long (" + std::to_string(path.size()) + " bytes): " + path;
		return false;
	}
	std::memcpy(out.sun_path, path.c_str(), path.size() + 1);
	return true;
}

/// Whether `dir` is the user's alone: a socket there takes edits and saves.
bool privateDir(const std::string& dir, std::string& error)
{
#ifdef _WIN32
	if (closedToOthers(dir)) return true;
	error = dir + " must be a directory of yours that no other user can open";
	return false;
#else
	struct stat st{};
	if (::lstat(dir.c_str(), &st) != 0) {
		error = "no directory " + dir;
		return false;
	}
	if (!S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 077) != 0) {
		error = dir + " must be a directory of yours that no one else can open (mode 0700)";
		return false;
	}
	return true;
#endif
}

bool makePrivateDir(const std::string& dir, std::string& error)
{
	std::error_code ec;
	const fs::path path(dir);
	if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
#ifdef _WIN32
	// closed as it is made; one that is there already is left as it is
	if (CreateDirectoryW(path.wstring().c_str(), nullptr))
		lockToUser(path.wstring());
#else
	::mkdir(dir.c_str(), 0700);	// left as it is when it exists
#endif
	return privateDir(dir, error);
}

/// Waits until one of the sockets has something to read, at most `ms`.
void waitForAny(const std::vector<Socket>& sockets, int ms)
{
	if (sockets.empty()) {	// WSAPoll refuses to wait for nothing
		std::this_thread::sleep_for(std::chrono::milliseconds(ms));
		return;
	}
#ifdef _WIN32
	std::vector<WSAPOLLFD> fds;
	for (const Socket s : sockets) fds.push_back({ s, POLLRDNORM, 0 });
	WSAPoll(fds.data(), ULONG(fds.size()), ms);
#else
	std::vector<pollfd> fds;
	for (const Socket s : sockets) fds.push_back({ s, POLLIN, 0 });
	::poll(fds.data(), nfds_t(fds.size()), ms);
#endif
}

/// Whether the brackets of a line of JSON nest deeper than a request needs.
bool tooDeep(const std::string& line)
{
	int depth = 0;
	bool quoted = false;
	for (size_t i = 0; i < line.size(); ++i) {
		const char c = line[i];
		if (quoted) {
			if (c == '\\') ++i;
			else if (c == '"') quoted = false;
		} else if (c == '"') {
			quoted = true;
		} else if (c == '[' || c == '{') {
			if (++depth > kMaxDepth) return true;
		} else if (c == ']' || c == '}') {
			--depth;
		}
	}
	return false;
}

/// The process id in "<session>.<pid>.sock", or 0.
long pidOf(const std::string& path)
{
	const std::string stem = fs::path(path).stem().string();
	const size_t dot = stem.rfind('.');
	return dot == std::string::npos ? 0 : std::atol(stem.c_str() + dot + 1);
}

/// Writes it all, or gives up at the deadline.
bool sendAll(Socket s, const std::string& data, Clock::time_point deadline)
{
	size_t sent = 0;
	while (sent < data.size()) {
		const auto n = ::send(s, data.data() + sent, int(data.size() - sent), kSendFlags);
		if (n > 0) {
			sent += size_t(n);
			continue;
		}
		if (n < 0 && !wouldBlock()) return false;
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
		if (left <= 0) return false;
		ready(s, true, int(std::min<long long>(left, 50)));
	}
	return true;
}

/// Reads what has arrived, until `into` is past `limit`. False when the other
/// end has hung up.
bool drain(Socket s, std::string& into, size_t limit)
{
	char buf[16384];
	while (into.size() <= limit) {
		const auto n = ::recv(s, buf, int(sizeof(buf)), 0);
		if (n <= 0) return n < 0 && wouldBlock();
		into.append(buf, size_t(n));
	}
	return true;
}

} // namespace

std::string runtimeDir()
{
	if (const char* env = std::getenv("FXFORGE_RUNTIME_DIR"); env && *env)
		return env;
#ifdef _WIN32
	if (const char* local = std::getenv("LOCALAPPDATA"); local && *local)
		return (fs::path(local) / "fxforge" / "run").string();
	std::error_code ec;
	return (fs::temp_directory_path(ec) / "fxforge-run").string();
#else
	return "/tmp/fxforge-" + std::to_string(::getuid());
#endif
}

std::string newSessionId()
{
	std::random_device random;
	char buf[8];
	std::snprintf(buf, sizeof(buf), "%06x", unsigned(random() & 0xffffff));
	return buf;
}

// ---- Request -------------------------------------------------------------------

Request::Request(intptr_t socket, json body)
	: m_socket(socket), m_body(std::move(body))
{
}

Request::Request(Request&& other) noexcept
	: m_socket(other.m_socket), m_body(std::move(other.m_body))
{
	other.m_socket = intptr_t(kNoSocket);
}

Request& Request::operator=(Request&& other) noexcept
{
	if (this != &other) {
		hangUp();
		m_socket = other.m_socket;
		m_body = std::move(other.m_body);
		other.m_socket = intptr_t(kNoSocket);
	}
	return *this;
}

Request::~Request() { hangUp(); }

void Request::hangUp()
{
	if (Socket(m_socket) != kNoSocket) closeSocket(Socket(m_socket));
	m_socket = intptr_t(kNoSocket);
}

bool Request::gone() const
{
	std::string ignored;
	return !drain(Socket(m_socket), ignored, kMaxRequest);
}

void Request::reply(const json& message)
{
	if (Socket(m_socket) == kNoSocket) return;
	sendAll(Socket(m_socket), message.dump(-1, ' ', false, json::error_handler_t::replace) + "\n",
		Clock::now() + std::chrono::milliseconds(kReplyTimeoutMs));
	hangUp();
}

// ---- Server --------------------------------------------------------------------

struct Server::Impl {
	struct Pending {
		Socket socket;
		std::string data;
		Clock::time_point since;
		bool tooLong = false;
	};
	Socket listener = kNoSocket;
	std::string path;
	std::function<void()> wake;
	std::thread thread;
	std::atomic<bool> stop{ false };
	std::mutex mutex;
	std::condition_variable arrived;
	std::deque<Request> waiting;	///< whole requests, under `mutex`
	std::vector<Pending> pending;	///< lines still coming in, the thread's own

	/// The server's thread: accepts, reads, and queues what is whole.
	void listen()
	{
		while (!stop) {
			size_t held = pending.size();
			{
				const std::lock_guard<std::mutex> lock(mutex);
				held += waiting.size();
			}
			std::vector<Socket> watched;
			if (held < kMaxClients) watched.push_back(listener);
			for (const Pending& p : pending) watched.push_back(p.socket);
			waitForAny(watched, kListenWaitMs);

			for (; held < kMaxClients; ++held) {
				const Socket c = ::accept(listener, nullptr, nullptr);
				if (c == kNoSocket) break;
				setNonBlocking(c);
				pending.push_back({ c, {}, Clock::now() });
			}
			for (size_t i = 0; i < pending.size();) {
				if (take(pending[i])) pending.erase(pending.begin() + std::ptrdiff_t(i));
				else ++i;
			}
		}
	}

	/// Reads what has come on one connection. True when done with it.
	bool take(Pending& p)
	{
		const bool open = drain(p.socket, p.data, kMaxRequest);
		const size_t end = p.data.find('\n');
		if (!open || (end == std::string::npos && Clock::now() - p.since > kLineTimeout)) {
			closeSocket(p.socket);
			return true;
		}
		// A line too long is read to its end all the same, and none of it
		// kept, so that the client is still there to hear why.
		p.tooLong = p.tooLong || std::min(end, p.data.size()) > kMaxRequest;
		if (end == std::string::npos) {
			if (p.tooLong) p.data.clear();
			return false;
		}
		if (p.tooLong) {
			Request(intptr_t(p.socket), {}).reply({ { "ok", false },
				{ "error", { { "code", "bad_request" }, { "message", "a request is at most 1 MiB" } } } });
			return true;
		}
		const std::string line = p.data.substr(0, end);
		const bool deep = tooDeep(line);
		Request request(intptr_t(p.socket), deep ? json() : json::parse(line, nullptr, false));
		if (!request.body().is_object()) {
			request.reply({ { "ok", false }, { "error", { { "code", "bad_request" },
				{ "message", deep ? "nested too deeply" : "not a JSON object" } } } });
			return true;
		}
		{
			const std::lock_guard<std::mutex> lock(mutex);
			waiting.push_back(std::move(request));
		}
		arrived.notify_all();
		if (wake) wake();
		return true;
	}

	void shut()
	{
		if (thread.joinable()) {
			stop = true;
			// a connection of our own ends the thread's wait at once
			const Socket knock = newSocket();
			sockaddr_un to;
			std::string ignored;
			if (knock != kNoSocket && addressOf(path, to, ignored))
				::connect(knock, reinterpret_cast<const sockaddr*>(&to), int(sizeof(to)));
			thread.join();
			if (knock != kNoSocket) closeSocket(knock);
		}
		if (listener != kNoSocket) closeSocket(listener);
		listener = kNoSocket;
		for (const Pending& p : pending) closeSocket(p.socket);
		pending.clear();
		waiting.clear();
	}
};

Server::Server() : m_impl(std::make_unique<Impl>()) {}
Server::~Server() { close(); }

bool Server::open(const std::string& dir, const std::string& session, std::string& error, std::function<void()> wake)
{
	close();
	const std::string path = (fs::path(dir) / (session + "." + std::to_string(processId()) + ".sock")).string();
	sockaddr_un address;
	// the length first: a path too long for a socket is not worth a directory
	if (!addressOf(path, address, error) || !makePrivateDir(dir, error))
		return false;
	std::error_code ec;
	fs::remove(path, ec);
	const Socket s = newSocket();
	if (s == kNoSocket || ::bind(s, reinterpret_cast<const sockaddr*>(&address), int(sizeof(address))) != 0
		|| ::listen(s, 64) != 0) {
		if (s != kNoSocket) closeSocket(s);
		error = "cannot listen at " + path;
		return false;
	}
#ifndef _WIN32
	::chmod(path.c_str(), 0600);
#endif
	m_impl->listener = s;
	m_impl->path = path;
	m_impl->wake = std::move(wake);
	m_impl->stop = false;
	m_impl->thread = std::thread([impl = m_impl.get()] { impl->listen(); });
	return true;
}

std::optional<Request> Server::poll()
{
	for (;;) {
		std::optional<Request> next;
		{
			const std::lock_guard<std::mutex> lock(m_impl->mutex);
			if (m_impl->waiting.empty()) return std::nullopt;
			next.emplace(std::move(m_impl->waiting.front()));
			m_impl->waiting.pop_front();
		}
		if (!next->gone()) return next;
	}
}

bool Server::wait(std::chrono::milliseconds timeout)
{
	if (!m_impl->thread.joinable()) {
		std::this_thread::sleep_for(timeout);
		return false;
	}
	std::unique_lock<std::mutex> lock(m_impl->mutex);
	return m_impl->arrived.wait_for(lock, timeout, [this] { return !m_impl->waiting.empty(); });
}

std::string Server::picturePath() const
{
	return fs::path(m_impl->path).replace_extension(".png").string();
}

void Server::close()
{
	if (m_impl->listener == kNoSocket) return;
	std::error_code ec;
	fs::remove(picturePath(), ec);
	m_impl->shut();
	fs::remove(m_impl->path, ec);
}

void Server::abandon() { m_impl->shut(); }

// ---- the client ----------------------------------------------------------------

std::vector<SessionAddress> findSessions(const std::string& dir)
{
	std::vector<SessionAddress> found;
	std::string error;
	if (!privateDir(dir, error)) return found;	// never talk to another's socket
	std::error_code ec;
	std::vector<fs::path> dead;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		const fs::path& path = it->path();
		if (path.extension() != ".sock") continue;
		const std::string stem = path.stem().string();
		const long pid = pidOf(path.string());
		if (pid <= 0) continue;
		// Only the process says whether it is gone: a busy editor can refuse
		// a connection too.
		if (!processRuns(pid)) dead.push_back(path);
		else found.push_back({ stem.substr(0, stem.rfind('.')), path.string() });
	}
	for (fs::path path : dead) {
		fs::remove(path, ec);
		fs::remove(path.replace_extension(".png"), ec);	// Server::picturePath
	}
	std::sort(found.begin(), found.end(), [](const SessionAddress& a, const SessionAddress& b) { return a.path < b.path; });
	return found;
}

CallStatus call(const SessionAddress& address, const json& request, json& reply, int timeoutMs, std::string& error)
{
	const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
	sockaddr_un to;
	if (!addressOf(address.path, to, error)) return CallStatus::Failed;
	const long pid = pidOf(address.path);
	auto unanswered = [&](const char* why) {
		std::error_code ec;
		const bool there = fs::exists(fs::symlink_status(address.path, ec)) && pid > 0 && processRuns(pid);
		error = there ? why : "the editor window is closed";
		return there ? CallStatus::Busy : CallStatus::Gone;
	};
	const Socket s = newSocket();
	if (s == kNoSocket) {
		error = "cannot make a socket";
		return CallStatus::Failed;
	}
	struct Closer {
		Socket s;
		~Closer() { closeSocket(s); }	// also tells the editor we gave up
	} closer{ s };

	if (::connect(s, reinterpret_cast<const sockaddr*>(&to), int(sizeof(to))) != 0) {
		// in progress, or refused: a queue that is full looks like either
		if (!ready(s, true, std::min(timeoutMs, 50)))
			return unanswered("the editor is not taking connections");
		int failed = 0;
#ifdef _WIN32
		int size = sizeof(failed);
		getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&failed), &size);
#else
		socklen_t size = sizeof(failed);
		::getsockopt(s, SOL_SOCKET, SO_ERROR, &failed, &size);
#endif
		if (failed != 0) return unanswered("the editor is not taking connections");
	}
	if (!sendAll(s, request.dump(-1, ' ', false, json::error_handler_t::replace) + "\n", deadline))
		return unanswered("the editor is not reading");
	std::string data;
	for (;;) {
		const bool open = drain(s, data, kMaxReply);
		const size_t end = data.find('\n');
		if (end != std::string::npos) {
			reply = json::parse(data.substr(0, end), nullptr, false);
			if (reply.is_object()) return CallStatus::Ok;
			error = "the editor's reply is not JSON";
			return CallStatus::Failed;
		}
		if (data.size() > kMaxReply) {
			error = "the editor's reply is too large";
			return CallStatus::Failed;
		}
		if (!open) {
			error = "the editor hung up without a reply";
			return CallStatus::Gone;
		}
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
		if (left <= 0)
			return unanswered("the editor did not answer (a dialog may be open there); the request will not run later");
		ready(s, false, int(std::min<long long>(left, 50)));
	}
}

} // namespace fx::live
