// The Model Context Protocol over stdio: JSON-RPC 2.0, one message a line.
// stdout carries only protocol messages; anything else goes to stderr.

#include "core/version.h"
#include "tool/tools.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace fx::tool {

namespace {

const char* const kProtocolVersions[] = { "2025-06-18", "2025-03-26", "2024-11-05" };

const char* const kInstructions =
	"FX Forge effects (.fxeffect files): timelines of particle, mesh, sound, event, force and collider tracks for games. "
	"These tools read, check, change and draw them; the file tools take the file's path and save their edits to it. "
	"A good loop: describe_effect to see the tracks, get_properties on the track to change, set_properties, then "
	"render_sheet to look at the result over time (render_frame for one moment) and validate_effect before finishing. "
	"get_schema lists every property of every track type. simulate_effect gives particle counts and events with no "
	"drawing. Curves over \"life\" run over a particle's age 0..1; curves over \"time\" over the track's seconds. "
	"Drawing needs the fxplay program and a Vulkan device; the other tools need neither. "
	"For an effect the user has open in the FX Forge editor, use the editor_* tools in place of the file tools: "
	"editor_sessions, then editor_state (tracks, groups, revision), editor_view to move the time and solo tracks, editor_capture to look, "
	"editor_apply to edit (one undo step; pass the revision you read), and editor_action save when the file should "
	"be written. A file tool on an open effect changes the file only: the window keeps its own copy.";

std::string base64(const std::string& in)
{
	static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((in.size() + 2) / 3 * 4);
	for (size_t i = 0; i < in.size(); i += 3) {
		const uint32_t a = uint8_t(in[i]);
		const uint32_t b = i + 1 < in.size() ? uint8_t(in[i + 1]) : 0;
		const uint32_t c = i + 2 < in.size() ? uint8_t(in[i + 2]) : 0;
		const uint32_t n = (a << 16) | (b << 8) | c;
		out += table[(n >> 18) & 63];
		out += table[(n >> 12) & 63];
		out += i + 1 < in.size() ? table[(n >> 6) & 63] : '=';
		out += i + 2 < in.size() ? table[n & 63] : '=';
	}
	return out;
}

json errorOf(const json& id, int code, const std::string& message)
{
	return { { "jsonrpc", "2.0" }, { "id", id }, { "error", { { "code", code }, { "message", message } } } };
}

json callTool(const json& params, const Context& ctx)
{
	const std::string name = params.value("name", "");
	const Tool* tool = findTool(name);
	json content = json::array();
	bool failed = false;
	if (!tool) {
		failed = true;
		content.push_back({ { "type", "text" }, { "text", "no tool called \"" + name + "\"" } });
	} else {
		try {
			json args = params.value("arguments", json::object());
			if (args.is_null()) args = json::object();
			if (!args.is_object())
				throw ToolError("arguments must be an object");
			const json result = tool->run(args, ctx);
			content.push_back({ { "type", "text" }, { "text", result.dump(1, '\t', false, json::error_handler_t::replace) } });
			// a picture the tool drew goes along, for the model to look at
			if (result.contains("image") && result["image"].is_string()) {
				std::ifstream file(result["image"].get<std::string>(), std::ios::binary);
				const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
				if (!bytes.empty())
					content.push_back({ { "type", "image" }, { "data", base64(bytes) }, { "mimeType", "image/png" } });
			}
		} catch (const ToolError& e) {
			failed = true;
			content.push_back({ { "type", "text" }, { "text", e.what() } });
		} catch (const std::exception& e) {
			failed = true;
			content.push_back({ { "type", "text" }, { "text", std::string("internal error: ") + e.what() } });
		}
	}
	return { { "content", content }, { "isError", failed } };
}

/// The reply to one message, or null for a notification.
json handle(const json& message, const Context& ctx)
{
	if (!message.is_object() || !message.contains("method") || !message["method"].is_string()) {
		if (message.is_object() && message.contains("id") && (message.contains("result") || message.contains("error")))
			return nullptr;	// a reply to something: this server asks nothing
		return errorOf(message.is_object() ? message.value("id", json()) : json(), -32600, "not a JSON-RPC request");
	}
	const std::string method = message["method"].get<std::string>();
	const bool notification = !message.contains("id");
	const json id = message.value("id", json());
	const json params = message.value("params", json::object());
	auto reply = [&](json result) -> json {
		if (notification) return nullptr;
		return { { "jsonrpc", "2.0" }, { "id", id }, { "result", std::move(result) } };
	};

	if (method == "initialize") {
		std::string version = kProtocolVersions[0];
		const std::string asked = params.is_object() ? params.value("protocolVersion", "") : "";
		for (const char* v : kProtocolVersions)
			if (asked == v) version = v;
		return reply({ { "protocolVersion", version },
			{ "capabilities", { { "tools", { { "listChanged", false } } } } },
			{ "serverInfo", { { "name", "fxforge" }, { "title", "FX Forge" }, { "version", FXFORGE_VERSION } } },
			{ "instructions", kInstructions } });
	}
	if (method == "ping")
		return reply(json::object());
	if (method == "tools/list") {
		json list = json::array();
		for (const Tool& t : tools()) {
			list.push_back({ { "name", t.name }, { "description", t.description }, { "inputSchema", t.inputSchema },
				{ "annotations", { { "readOnlyHint", t.readOnly }, { "destructiveHint", t.overwrites }, { "openWorldHint", false } } } });
		}
		return reply({ { "tools", list } });
	}
	if (method == "tools/call") {
		if (!params.is_object() || !params.contains("name") || !params["name"].is_string())
			return notification ? json(nullptr) : errorOf(id, -32602, "tools/call needs a tool name");
		return reply(callTool(params, ctx));
	}
	if (notification)
		return nullptr;	// initialized, cancelled... nothing to do
	return errorOf(id, -32601, "method not found: " + method);
}

} // namespace

int serveMcp(const Context& ctx)
{
#ifdef _WIN32
	// one "\n" a message, not "\r\n"
	_setmode(_fileno(stdout), _O_BINARY);
	_setmode(_fileno(stdin), _O_BINARY);
#endif
	std::ios::sync_with_stdio(false);
	std::string line;
	while (std::getline(std::cin, line)) {
		if (line.find_first_not_of(" \t\r") == std::string::npos)
			continue;
		json reply;
		const json message = json::parse(line, nullptr, false);
		if (message.is_discarded()) {
			reply = errorOf(nullptr, -32700, "parse error");
		} else {
			try {
				reply = handle(message, ctx);
			} catch (const std::exception& e) {
				reply = errorOf(message.is_object() ? message.value("id", json()) : json(), -32603, e.what());
			}
		}
		if (!reply.is_null()) {
			// one line a message: dump() escapes any newline inside strings
			std::cout << reply.dump(-1, ' ', false, json::error_handler_t::replace) << "\n" << std::flush;
		}
	}
	return 0;
}

} // namespace fx::tool
