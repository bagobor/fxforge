#include "tool/live_tools.h"

#include "core/live_ipc.h"

#include <filesystem>
#include <string>
#include <system_error>

namespace fs = std::filesystem;

namespace fx::tool {

namespace {

constexpr int kCallTimeoutMs = 5000;
/// Listing asks every window; one that is stuck must not hold up the rest long.
constexpr int kListTimeoutMs = 500;

std::string text(const json& error) { return error.dump(-1, ' ', false, json::error_handler_t::replace); }

[[noreturn]] void refuse(const char* code, const std::string& message)
{
	throw ToolError(text({ { "code", code }, { "message", message } }));
}

/// Sends a tool's arguments, less the session, to that window.
json ask(const char* method, const json& args)
{
	if (!args.contains("session") || !args["session"].is_string())
		refuse("bad_request", "\"session\" is needed: see editor_sessions");
	const std::string session = args["session"].get<std::string>();
	json params = args;
	params.erase("session");
	for (const live::SessionAddress& address : live::findSessions(live::runtimeDir())) {
		if (address.session != session)
			continue;
		json reply;
		std::string error;
		switch (live::call(address, { { "method", method }, { "params", params } }, reply, kCallTimeoutMs, error)) {
		case live::CallStatus::Ok: break;
		case live::CallStatus::Gone: refuse("session_closed", error);
		case live::CallStatus::Busy: refuse("editor_busy", error);
		case live::CallStatus::Failed: refuse("channel_failed", error);
		}
		if (reply.value("ok", false))
			return reply.value("result", json::object());
		throw ToolError(text(reply.value("error", json::object())));
	}
	refuse("session_closed", "no editor window with session " + session + ": see editor_sessions");
}

json sessions()
{
	json out = json::array();
	for (const live::SessionAddress& address : live::findSessions(live::runtimeDir())) {
		json reply;
		std::string error;
		const live::CallStatus status = live::call(address, { { "method", "hello" } }, reply, kListTimeoutMs, error);
		if (status == live::CallStatus::Ok && reply.value("ok", false))
			out.push_back(reply.value("result", json::object()));
		else if (status == live::CallStatus::Busy)
			out.push_back({ { "session", address.session }, { "busy", true } });
	}
	return out;
}

bool sameFile(const fs::path& a, const fs::path& b)
{
	std::error_code ec;
	// the files themselves: a link or another spelling is still one effect
	if (fs::equivalent(a, b, ec) && !ec)
		return true;
	const fs::path left = fs::weakly_canonical(fs::absolute(a, ec), ec);
	return !ec && left == fs::weakly_canonical(fs::absolute(b, ec), ec);
}

const char* const kSession = R"("session": { "type": "string", "description": "A window, from editor_sessions." })";
const char* const kDocument =
	R"("document": { "type": "string", "description": "The effect in that window, from editor_sessions or editor_state. It changes when the window opens another." })";
const char* const kRevision =
	R"("expectedRevision": { "type": "integer", "description": "The revision you read. The call is refused if the effect changed since." })";

json schema(std::initializer_list<const char*> members, std::vector<std::string> required)
{
	std::string body = "{";
	for (const char* m : members) body += (body.size() > 1 ? ", " : "") + std::string(m);
	return { { "type", "object" }, { "properties", json::parse(body + "}") }, { "required", required } };
}

} // namespace

void noteOpenInEditor(json& result)
{
	const auto saved = result.find("saved");
	if (saved == result.end() || !saved->is_string())
		return;
	// the file is written by now: nothing here may turn that into a failure
	try {
		const fs::path written = saved->get<std::string>();
		for (const json& window : sessions()) {
			const std::string open = window.value("path", "");
			if (open.empty() || !sameFile(written, open))
				continue;
			result["openInEditor"] = { { "session", window.value("session", "") }, { "dirty", window.value("dirty", false) },
				{ "note", "the window still holds its own copy; saving there overwrites this change" } };
			return;
		}
	} catch (const std::exception&) {
	}
}

void addLiveTools(std::vector<Tool>& list)
{
	list.push_back({ "editor_sessions",
		"Lists the FX Forge editor windows open on this machine: session, document, effect name, file, unsaved "
		"changes and revision. A window that does not answer (a dialog is up there) is listed as busy.",
		schema({}, {}), true,
		[](const json&, const Context&) { return json{ { "sessions", sessions() } }; } });

	list.push_back({ "editor_state",
		"What an editor window shows: the effect's tracks (with the events of event tracks), stages, parameters and groups, the selection, the view solo, time, playing, "
		"camera and revision. Read it before editor_apply.",
		schema({ kSession, kDocument }, { "session", "document" }), true,
		[](const json& args, const Context&) { return ask("state", args); } });

	list.push_back({ "editor_view",
		"Changes what the window shows and leaves the effect and its file alone: seek (which pauses), play or "
		"pause, select tracks, solo tracks or a group (null clears the solo), move the camera. Returns the new state.",
		schema({ kSession, kDocument,
			R"("timeS": { "type": "number", "description": "Seek here, in seconds." })",
			R"("play": { "type": "boolean" })", R"("pause": { "type": "boolean" })",
			R"("select": { "type": "array", "items": { "type": "integer" }, "description": "Track ids." })",
			R"("camera": { "type": "object", "description": "Where to look from; the parts left out stay. editor_state gives the present one.", "properties": {
				"target": { "type": "array", "items": { "type": "number" }, "minItems": 3, "maxItems": 3 },
				"distance": { "type": "number" }, "yaw": { "type": "number", "description": "Degrees around +Y." },
				"pitch": { "type": "number", "description": "Degrees above the horizon." } } })",
			R"("solo": { "type": ["object", "null"], "description": "{\"trackIds\": [..]}, {\"group\": name} or null." })" },
			{ "session", "document" }), true,
		[](const json& args, const Context&) { return ask("view", args); } });

	list.push_back({ "editor_capture",
		"A picture of the window's 3D view as it stands, at its time, camera and solo, without the overlay. "
		"Returns the image with timeS, revision and camera. Seek or solo with editor_view first.",
		schema({ kSession, kDocument }, { "session", "document" }), true,
		[](const json& args, const Context&) { return ask("capture", args); } });

	list.push_back({ "editor_apply",
		"Edits the effect in the window, as one step of its undo history named by undoLabel. All ops apply or none. "
		"Ops: {op: \"set\", trackId?, id, value} with the property ids of get_properties (no trackId for effect "
		"properties); {op: \"track.add\", type, simulation?, name?, start?, end?, as?}; {op: \"track.duplicate\", "
		"trackId, name?, as?}; {op: \"track.remove\", trackId}; {op: \"track.move\", trackId, to}; {op: \"stages.set\", "
		"stages}, {op: \"parameters.set\", parameters} and {op: \"events.set\", trackId, events} replace the whole list; {op: \"group.set\", name, trackIds}; "
		"{op: \"group.remove\", name}. Later ops can use the \"as\" of a new track in place of its id, so one call can add "
		"a track and set it up. Returns the values set and the ids of tracks added. The file is written only by "
		"editor_action save. Refused while the user drags or types there; try again.",
		schema({ kSession, kDocument, kRevision,
			R"("undoLabel": { "type": "string", "maxLength": 100, "description": "What the user reads next to Undo: one line." })",
			R"("ops": { "type": "array", "minItems": 1, "items": { "type": "object", "properties": {
				"op": { "type": "string", "enum": ["set", "track.add", "track.duplicate", "track.remove", "track.move", "stages.set", "parameters.set", "events.set", "group.set", "group.remove"] },
				"trackId": { "type": ["integer", "string"], "description": "A track's id, or the \"as\" of an op before this one." },
				"id": { "type": "string", "description": "For set: the property." }, "value": {},
				"type": { "type": "string", "enum": ["particles", "mesh", "sound", "events", "force", "collider", "decal", "ribbon", "light"] },
				"simulation": { "type": "string", "enum": ["free", "dynamic", "fluid"], "description": "Particles only." },
				"name": { "type": "string" }, "start": { "type": "number" }, "end": { "type": "number" },
				"as": { "type": "string", "description": "What later ops of this call name the new track by." },
				"to": { "type": "integer", "description": "New index for track.move, from 0." },
				"stages": { "type": "array", "items": { "type": "object", "properties": {
					"name": { "type": "string" }, "start": { "type": "number" }, "loop": { "type": "boolean" }, "crossfade": { "type": "number" } },
					"required": ["name", "start"] } },
				"parameters": { "type": "array", "description": "Inputs a game sets; see edit_parameters.", "items": { "type": "object", "properties": {
					"name": { "type": "string" }, "type": { "type": "string", "enum": ["number", "color"] },
					"value": { "type": "number", "description": "The value until the game sets one (default max)." },
					"min": { "type": "number" }, "max": { "type": "number" },
					"color": { "type": "array", "items": { "type": "number" }, "minItems": 3, "maxItems": 3 },
					"links": { "type": "array", "items": { "type": "object", "properties": {
						"trackId": { "type": ["integer", "string"] },
						"property": { "type": "string", "description": "Property id, e.g. emitter.rate or track.tint." },
						"mode": { "type": "string", "enum": ["multiply", "replace", "add"] },
						"from": { "type": "number", "description": "What min gives (default 0)." },
						"to": { "type": "number", "description": "What max gives (default 1)." } }, "required": ["trackId", "property"] } } },
					"required": ["name"] } },
				"events": { "type": "array", "items": { "type": "object", "properties": {
					"time": { "type": "number" }, "name": { "type": "string" }, "payload": { "type": "string" } },
					"required": ["time", "name"] } },
				"trackIds": { "type": "array", "items": { "type": ["integer", "string"] } } },
				"required": ["op"] } })" },
			{ "session", "document", "expectedRevision", "undoLabel", "ops" }), false,
		[](const json& args, const Context&) { return ask("apply", args); } });

	list.push_back({ "editor_action",
		"Undo, redo or save in the window. Save writes the effect to the file it was opened from.",
		schema({ kSession, kDocument, kRevision, R"("action": { "type": "string", "enum": ["undo", "redo", "save"] })" },
			{ "session", "document", "action" }), false,
		[](const json& args, const Context&) { return ask("action", args); } });
}

} // namespace fx::tool
