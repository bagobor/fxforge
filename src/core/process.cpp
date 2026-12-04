#include "core/process.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace fx {

#ifdef _WIN32

int runProcess(const std::vector<std::string>& argv, std::string* output, bool mergeErrors)
{
	if (argv.empty())
		return -1;
	// cmd.exe reads the line: every argument is quoted. Refused: an argument
	// with a quote or a percent sign (no quoting protects those), with a
	// control character, or ending in a backslash (it would escape the
	// closing quote for the program that parses the line).
	std::string line = "\"";
	for (size_t i = 0; i < argv.size(); ++i) {
		const std::string& a = argv[i];
		if (a.find_first_of("\"%") != std::string::npos || (!a.empty() && a.back() == '\\'))
			return -1;
		for (unsigned char c : a)
			if (c < 0x20 || c == 0x7f)
				return -1;
		line += (i ? " \"" : "\"") + argv[i] + "\"";
	}
	line += mergeErrors ? " 2>&1\"" : "\"";
	FILE* pipe = _popen(line.c_str(), "r");
	if (!pipe)
		return -1;
	char buf[4096];
	size_t n = 0;
	while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0)
		if (output) output->append(buf, n);
	return _pclose(pipe);
}

#else

int runProcess(const std::vector<std::string>& argv, std::string* output, bool mergeErrors)
{
	if (argv.empty())
		return -1;
	int fds[2] = { -1, -1 };
	if (pipe(fds) != 0)
		return -1;
	std::vector<char*> args;
	for (const std::string& a : argv)
		args.push_back(const_cast<char*>(a.c_str()));
	args.push_back(nullptr);
	const pid_t pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return -1;
	}
	if (pid == 0) {
		// the child: its output goes down the pipe, and it reads nothing
		// (the parent's stdin may be an MCP client's)
		dup2(fds[1], STDOUT_FILENO);
		if (mergeErrors) dup2(fds[1], STDERR_FILENO);
		close(fds[0]);
		close(fds[1]);
		// (open, not fopen: between fork and exec in a program with other
		// threads, nothing may allocate)
		const int devnull = open("/dev/null", O_RDONLY);
		if (devnull >= 0) dup2(devnull, STDIN_FILENO);
		execvp(args[0], args.data());
		_exit(127);
	}
	close(fds[1]);
	char buf[4096];
	for (;;) {
		const ssize_t n = read(fds[0], buf, sizeof(buf));
		if (n > 0) {
			if (output) output->append(buf, size_t(n));
		} else if (n == 0 || errno != EINTR) {
			break;
		}
	}
	close(fds[0]);
	int status = 0;
	if (waitpid(pid, &status, 0) < 0)
		return -1;
	if (WIFEXITED(status)) {
		const int code = WEXITSTATUS(status);
		return code == 127 ? -1 : code;
	}
	// it started and was killed (a crash, say): not "could not start"
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return -1;
}

#endif

std::string findProgram(const std::string& name)
{
	const char* path = std::getenv("PATH");
	if (!path)
		return {};
#ifdef _WIN32
	const char sep = ';';
	const std::vector<std::string> suffixes = { ".exe", "" };
#else
	const char sep = ':';
	const std::vector<std::string> suffixes = { "" };
#endif
	std::string dir;
	std::error_code ec;
	auto tryDir = [&]() -> std::string {
		if (dir.empty())
			return {};
		for (const std::string& s : suffixes) {
			const fs::path p = fs::path(dir) / (name + s);
			if (fs::is_regular_file(p, ec))
				return p.string();
		}
		return {};
	};
	for (const char* c = path;; ++c) {
		if (*c == sep || *c == '\0') {
			if (std::string found = tryDir(); !found.empty())
				return found;
			dir.clear();
			if (*c == '\0')
				break;
		} else {
			dir += *c;
		}
	}
	return {};
}

std::string executableDir(const char* argv0)
{
	if (!argv0 || !*argv0)
		return {};
	std::error_code ec;
	fs::path p(argv0);
	if (!p.has_parent_path()) {
		const std::string found = findProgram(p.string());
		if (found.empty())
			return {};
		p = found;
	}
	const fs::path full = fs::weakly_canonical(fs::absolute(p, ec), ec);
	return ec ? std::string() : full.parent_path().string();
}

} // namespace fx
