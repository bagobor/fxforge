#pragma once

// The tools fxtool offers, each a function from JSON arguments to a JSON
// result. The command line (fxtool call, and the shorter commands built on
// it) and the MCP server (fxtool mcp) run the same list.

#include <nlohmann/json.hpp>

#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace fx::tool {

using json = nlohmann::json;

/// What a tool throws when it cannot do what was asked; the message goes to
/// the caller as it is.
struct ToolError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

struct Context {
	std::string player;	///< fxplay, for the tools that draw
};

struct Tool {
	std::string name;
	std::string description;
	json inputSchema;
	bool readOnly = true;	///< writes no file
	/// A result may name a PNG under "image": the MCP server sends the
	/// picture along with the text.
	std::function<json(const json& args, const Context& ctx)> run;
	bool overwrites = false;	///< may replace a file that is already there
};

const std::vector<Tool>& tools();
const Tool* findTool(const std::string& name);

/// Where fxplay is: $FXFORGE_PLAYER, next to this program, or on the PATH.
std::string findPlayer(const char* argv0);

/// Serves the tools over the Model Context Protocol on stdin and stdout
/// until the input closes. Returns the process exit code.
int serveMcp(const Context& ctx);

} // namespace fx::tool
