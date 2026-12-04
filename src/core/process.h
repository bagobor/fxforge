#pragma once

// Running other programs: the video writer's ffmpeg step and fxtool's calls
// to the player. Arguments go to the program as they are, never through a
// shell.

#include <string>
#include <vector>

namespace fx {

/// Runs argv[0] (looked up on PATH when it has no slash) and waits. With
/// `output`, what it prints to stdout and stderr is collected there. Returns
/// the exit code, -1 when it could not start, or 128 + the signal's number
/// when it was killed (a crash).
/// With `mergeErrors` false, only stdout is collected and stderr goes where
/// this program's does.
int runProcess(const std::vector<std::string>& argv, std::string* output = nullptr, bool mergeErrors = true);

/// The full path of a program on PATH, or "" when there is none.
std::string findProgram(const std::string& name);

/// The folder of the running executable, from its argv[0] ("" if unknown).
std::string executableDir(const char* argv0);

} // namespace fx
