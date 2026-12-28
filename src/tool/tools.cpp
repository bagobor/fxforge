#include "tool/tools.h"

#include "core/assets.h"
#include "core/godot_export.h"
#include "core/inspect.h"
#include "core/player.h"
#include "core/process.h"
#include "core/serialize.h"
#include "core/video.h"
#include "tool/live_tools.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace fx::tool {

namespace {

// ---- arguments -------------------------------------------------------------

std::string text(const json& args, const char* key)
{
	if (!args.contains(key) || !args[key].is_string() || args[key].get<std::string>().empty())
		throw ToolError(std::string("\"") + key + "\" is needed (a string)");
	return args[key].get<std::string>();
}

template <class T>
T opt(const json& args, const char* key, T fallback)
{
	if (!args.contains(key) || args[key].is_null())
		return fallback;
	try {
		return args[key].get<T>();
	} catch (const json::exception&) {
		throw ToolError(std::string("\"") + key + "\" has the wrong type");
	}
}

/// A number a float can hold: JSON has no infinity, but 1e39 turns into one
/// (and would be saved as null).
float finite(const json& from, const char* key, float fallback)
{
	if (!from.contains(key) || from[key].is_null())
		return fallback;
	if (!from[key].is_number() || !std::isfinite(from[key].get<float>()))
		throw ToolError(std::string("\"") + key + "\" is a number, and not one that large");
	return from[key].get<float>();
}

std::string lowerExtension(const std::string& path)
{
	std::string ext = fs::path(path).extension().string();
	std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
	return ext;
}

void requireEffectName(const std::string& path)
{
	if (lowerExtension(path) != ".fxeffect")
		throw ToolError("effect files end in .fxeffect: " + path);
}

Effect load(const json& args, std::string* pathOut = nullptr)
{
	const std::string path = text(args, "path");
	requireEffectName(path);
	Effect e;
	std::string error;
	if (!loadEffect(path, e, error))
		throw ToolError("could not open " + path + ": " + error);
	if (pathOut) *pathOut = path;
	return e;
}

/// Writes the effect to "save_as", or back to where it came from.
std::string save(const Effect& effect, const json& args)
{
	const std::string path = opt<std::string>(args, "save_as", text(args, "path"));
	requireEffectName(path);
	std::string error;
	if (!saveEffect(path, effect, error))
		throw ToolError("could not save " + path + ": " + error);
	return path;
}

Track* trackOf(Effect& effect, const json& args, const char* key = "track")
{
	if (!args.contains(key) || args[key].is_null())
		throw ToolError(std::string("\"") + key + "\" is needed: a track's index (from 0), \"#id\" or name");
	std::string error;
	Track* t = inspect::findTrack(effect, args[key], error);
	if (!t)
		throw ToolError(error);
	return t;
}

/// The track an edit names, or null for the effect itself (no track, null,
/// or "effect").
Track* optionalTrack(Effect& effect, const json& args)
{
	if (!args.contains("track") || args["track"].is_null())
		return nullptr;
	if (args["track"].is_string() && args["track"].get<std::string>() == "effect")
		return nullptr;
	return trackOf(effect, args);
}

std::string slug(const std::string& s)
{
	std::string out;
	for (char c : s) {
		if (std::isalnum(static_cast<unsigned char>(c))) out += char(std::tolower(static_cast<unsigned char>(c)));
		else if (!out.empty() && out.back() != '_') out += '_';
	}
	while (!out.empty() && out.back() == '_') out.pop_back();
	return out.empty() ? "effect" : out;
}

json problemsOf(const Effect& effect, const std::string& path) { return inspect::validate(effect, path); }

// ---- drawing, through fxplay -------------------------------------------------

std::string tempPicture(const std::string& effectPath, const char* kind)
{
	static std::atomic<unsigned> counter{ 0 };
	std::error_code ec;
	// A folder of this process's own. The temporary folder may be shared
	// (/tmp), where a fixed name could be someone else's folder or a link
	// to anywhere: mkdtemp makes a new one only this user can open.
	static const fs::path dir = [] {
		std::error_code e;
		const fs::path base = fs::temp_directory_path(e);
#ifdef _WIN32
		// per user already
		const fs::path made = base / ("fxforge-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		fs::create_directories(made, e);
		return made;
#else
		std::string pattern = (base / "fxforge-XXXXXX").string();
		const char* made = mkdtemp(pattern.data());
		if (!made)
			throw ToolError("cannot make a temporary folder in " + base.string() + ": give \"out\"");
		return fs::path(made);
#endif
	}();
	const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
	return (dir / (slug(fs::path(effectPath).stem().string()) + "_" + kind + "_" + std::to_string(stamp) + "_"
		+ std::to_string(counter++) + ".png")).string();
}

std::string number(double v)
{
	char buf[48];
	std::snprintf(buf, sizeof(buf), "%.6g", v);
	return buf;
}

void viewArguments(const json& args, std::vector<std::string>& argv, int width, int height)
{
	width = opt<int>(args, "width", width);
	height = opt<int>(args, "height", height);
	if (width < 16 || height < 16 || width > 4096 || height > 4096)
		throw ToolError("width and height go from 16 to 4096");
	argv.insert(argv.end(), { "--width", std::to_string(width), "--height", std::to_string(height) });
	if (args.contains("camera") && args["camera"].is_object()) {
		const json& c = args["camera"];
		const json target = c.value("target", json::array({ 0, 1, 0 }));
		if (!target.is_array() || target.size() != 3 || !target[0].is_number() || !target[1].is_number() || !target[2].is_number())
			throw ToolError("camera.target is [x, y, z]");
		argv.push_back("--camera");
		argv.push_back(number(target[0].get<double>()) + " " + number(target[1].get<double>()) + " " + number(target[2].get<double>())
			+ " " + number(opt<double>(c, "distance", 7.0)) + " " + number(opt<double>(c, "yaw", 35.0)) + " "
			+ number(opt<double>(c, "pitch", 22.0)));
	} else {
		if (args.contains("yaw")) argv.insert(argv.end(), { "--yaw", number(opt<double>(args, "yaw", 35.0)) });
		if (args.contains("pitch")) argv.insert(argv.end(), { "--pitch", number(opt<double>(args, "pitch", 22.0)) });
		if (args.contains("zoom")) argv.insert(argv.end(), { "--zoom", number(opt<double>(args, "zoom", 1.0)) });
	}
	if (!opt<bool>(args, "grid", true)) argv.push_back("--no-grid");
	if (args.contains("renderer")) {
		const std::string renderer = opt<std::string>(args, "renderer", "");
		if (renderer != "vsd" && renderer != "classic")
			throw ToolError("renderer is \"vsd\" or \"classic\"");
		argv.insert(argv.end(), { "--renderer", renderer });
	}
}

/// Runs fxplay headless on an effect and returns what it reports.
json play(const Context& ctx, const std::string& effectPath, std::vector<std::string> extra)
{
	if (ctx.player.empty())
		throw ToolError("fxplay was not found: build it (it needs Vulkan), put it next to fxtool or on the PATH, "
						"or set FXFORGE_PLAYER to its path");
	// (a name starting with a dash would be read as an option)
	std::vector<std::string> argv = { ctx.player, !effectPath.empty() && effectPath[0] == '-' ? "./" + effectPath : effectPath,
		"--headless", "--json" };
	argv.insert(argv.end(), extra.begin(), extra.end());
	std::string output;
	const int code = runProcess(argv, &output, false);
	if (code < 0)
		throw ToolError("could not run " + ctx.player);
	const json report = json::parse(output, nullptr, false);
	if (report.is_discarded() || !report.is_object())
		throw ToolError("fxplay failed (exit code " + std::to_string(code) + ")" + (output.empty() ? "" : ": " + output));
	if (!report.value("ok", false)) {
		std::string why;
		for (const json& e : report.value("errors", json::array()))
			why += (why.empty() ? "" : "; ") + e.get<std::string>();
		throw ToolError("fxplay: " + (why.empty() ? "failed" : why));
	}
	return report;
}

/// The parts of fxplay's report a caller wants next to its picture.
json reportSummary(const json& report)
{
	json out;
	if (!report.value("outputs", json::array()).empty())
		out = report["outputs"][0];
	for (const char* key : { "camera", "renderer", "maxParticles" })
		if (report.contains(key)) out[key] = report[key];
	if (!report.value("events", json::array()).empty()) out["events"] = report["events"];
	if (!report.value("problems", json::array()).empty()) out["problems"] = report["problems"];
	return out;
}

const json kViewSchema = json::parse(R"({
	"width": { "type": "integer", "description": "Picture width in pixels." },
	"height": { "type": "integer", "description": "Picture height in pixels." },
	"camera": {
		"type": "object",
		"description": "A fixed view instead of framing the effect: look at target from distance, angles in degrees. Results report the camera used, so one render's camera can be adjusted for the next.",
		"properties": {
			"target": { "type": "array", "items": { "type": "number" }, "minItems": 3, "maxItems": 3 },
			"distance": { "type": "number" },
			"yaw": { "type": "number" },
			"pitch": { "type": "number" }
		}
	},
	"yaw": { "type": "number", "description": "Degrees around the up axis, keeping the automatic framing (default 35)." },
	"pitch": { "type": "number", "description": "Degrees above the horizon, keeping the automatic framing (default 22; 89 looks straight down)." },
	"zoom": { "type": "number", "description": "Closer than the automatic framing when above 1, further when below." },
	"grid": { "type": "boolean", "description": "Show the ground grid (default true)." },
	"renderer": { "type": "string", "enum": ["vsd", "classic"], "description": "vsd (default): lit, shadowed. classic: plain forward renderer." }
})");

json schemaOf(const char* own, std::vector<std::string> required, bool view = false)
{
	json properties = json::parse(own);
	if (view)
		properties.update(kViewSchema);
	return { { "type", "object" }, { "properties", properties }, { "required", required } };
}

const char* const kPathProperty = R"("path": { "type": "string", "description": "The .fxeffect file." })";
const char* const kSaveAsProperty =
	R"("save_as": { "type": "string", "description": "Write the result to this .fxeffect instead of changing the file in place." })";
const char* const kTrackProperty =
	R"("track": { "description": "A track: its index (from 0), \"#id\" or its name.", "type": ["integer", "string"] })";

std::string object(std::initializer_list<const char*> members)
{
	std::string out = "{";
	for (const char* m : members) out += (out.size() > 1 ? ", " : "") + std::string(m);
	return out + "}";
}

// ---- the tools ----------------------------------------------------------------

std::vector<Tool> build()
{
	std::vector<Tool> list;

	list.push_back({ "list_effects",
		"Finds .fxeffect files under a folder (default: the working folder) and gives each one's name, length and track count.",
		schemaOf(R"({ "dir": { "type": "string", "description": "Folder to search, a few levels deep." } })", {}), true,
		[](const json& args, const Context&) {
			const fs::path root = opt<std::string>(args, "dir", ".");
			std::error_code ec;
			if (!fs::is_directory(root, ec))
				throw ToolError("not a folder: " + root.string());
			json found = json::array();
			auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
			for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
				const std::string name = it->path().filename().string();
				if (it->is_directory(ec)) {
					if (it.depth() >= 5 || name == "build" || name == "_deps" || name == "node_modules" || (name.size() > 1 && name[0] == '.'))
						it.disable_recursion_pending();
					continue;
				}
				if (lowerExtension(name) != ".fxeffect")
					continue;
				json row = { { "path", it->path().generic_string() } };
				Effect e;
				std::string error;
				if (loadEffect(it->path().string(), e, error)) {
					row["name"] = e.name;
					row["duration"] = inspect::tidy(e.duration);
					row["tracks"] = e.tracks.size();
					row["stages"] = e.stages.size();
				} else {
					row["error"] = error;
				}
				found.push_back(std::move(row));
				if (found.size() >= 200)
					break;
			}
			return json{ { "effects", found } };
		} });

	list.push_back({ "describe_effect",
		"An effect at a glance: name, length, loop, stages, one line per track (index, name, type, start, end and the main "
		"settings) and any problems found. Start here before reading or changing properties.",
		schemaOf(object({ kPathProperty }).c_str(), { "path" }), true,
		[](const json& args, const Context&) {
			std::string path;
			const Effect e = load(args, &path);
			json out = inspect::describeEffect(e);
			out["path"] = path;
			out["problems"] = problemsOf(e, path);
			return out;
		} });

	list.push_back({ "get_properties",
		"The editable properties of one track, or of the effect itself when no track is given (name, duration, loop, "
		"background, stage0.*...). Each has an id, kind, value, range and options. Curves show a constant or their keys.",
		schemaOf(object({ kPathProperty, kTrackProperty,
			R"("ids": { "type": "array", "items": { "type": "string" }, "description": "Only these property ids." })",
			R"("match": { "type": "string", "description": "Only ids containing this text, e.g. \"color\" or \"emitter.\"." })" }).c_str(),
			{ "path" }), true,
		[](const json& args, const Context&) {
			Effect e = load(args);
			Track* t = optionalTrack(e, args);
			json props = inspect::describeProperties(e, t);
			const auto ids = opt<std::vector<std::string>>(args, "ids", {});
			const std::string match = opt<std::string>(args, "match", "");
			if (!ids.empty() || !match.empty()) {
				json kept = json::array();
				for (const json& p : props) {
					const std::string id = p["id"].get<std::string>();
					const bool byId = !ids.empty() && std::find(ids.begin(), ids.end(), id) != ids.end();
					const bool byMatch = !match.empty() && id.find(match) != std::string::npos;
					if (byId || byMatch) kept.push_back(p);
				}
				if (kept.empty())
					throw ToolError("no property matches; call get_properties without \"ids\" and \"match\" to list them all");
				props = std::move(kept);
			}
			json out = { { "properties", props } };
			if (t) out["track"] = { { "index", e.indexOf(t->id) }, { "name", t->name }, { "type", toString(t->type()) } };
			else out["track"] = nullptr;
			return out;
		} });

	list.push_back({ "set_properties",
		"Changes properties and saves the effect. Each edit names a property id, a value and the track it is on (leave "
		"the track out for effect properties). Values: number, true/false, string, enum option name, [x, y, z], or for "
		"curves a constant or {\"keys\": [[time, value, \"step|linear|smooth\"], ...]}. Values are clamped to the "
		"property's range. All edits apply or none: one bad edit leaves the file untouched. Returns the new values.",
		schemaOf(object({ kPathProperty, kSaveAsProperty,
			R"("edits": { "type": "array", "minItems": 1, "items": { "type": "object", "properties": {
				"track": { "description": "Index, \"#id\" or name; leave out for effect properties.", "type": ["integer", "string"] },
				"id": { "type": "string", "description": "Property id, e.g. emitter.rate or track.start." },
				"value": { "description": "The new value." } }, "required": ["id", "value"] } })" }).c_str(),
			{ "path", "edits" }), false,
		[](const json& args, const Context&) {
			std::string path;
			Effect e = load(args, &path);
			if (!args.contains("edits") || !args["edits"].is_array() || args["edits"].empty())
				throw ToolError("\"edits\" is needed: a list of { track?, id, value }");
			json after = json::array();
			std::vector<std::pair<uint32_t, std::string>> touched;
			size_t n = 0;
			for (const json& edit : args["edits"]) {
				++n;
				const std::string where = "edit " + std::to_string(n) + ": ";
				if (!edit.is_object() || !edit.contains("id") || !edit["id"].is_string() || !edit.contains("value"))
					throw ToolError(where + "an edit is { track?, id, value }");
				Track* t = nullptr;
				try {
					t = optionalTrack(e, edit);
				} catch (const ToolError& err) {
					throw ToolError(where + err.what());
				}
				std::string error;
				if (!inspect::setProperty(e, t, edit["id"].get<std::string>(), edit["value"], error))
					throw ToolError(where + error);
				touched.push_back({ t ? t->id : 0, edit["id"].get<std::string>() });
			}
			// The values are read back under the ids they were set by: sorting
			// the stages afterwards can give a moved stage another number.
			bool stagesTouched = false;
			for (const auto& [id, prop] : touched) {
				Track* t = id ? e.find(id) : nullptr;
				const std::vector<Property> props = t ? trackProperties(*t) : effectProperties(e);
				if (const Property* p = findProperty(props, prop)) {
					json row = inspect::describeProperty(*p);
					json slim = { { "id", row["id"] }, { "value", row.value("value", json()) } };
					if (t) slim["track"] = t->name;
					after.push_back(std::move(slim));
				}
				stagesTouched = stagesTouched || (!t && prop.rfind("stage", 0) == 0);
			}
			e.settle();
			const std::string saved = save(e, args);
			json out = { { "saved", saved }, { "applied", touched.size() }, { "values", after }, { "problems", problemsOf(e, saved) } };
			// stages are kept in time order: where each one is now
			if (stagesTouched) out["stages"] = inspect::describeEffect(e)["stages"];
			return out;
		} });

	list.push_back({ "edit_tracks",
		"Adds, removes, copies and reorders tracks, then saves. Operations run in order: "
		"{op: \"add\", type, simulation?, name?, start?, end?}, {op: \"remove\", track}, {op: \"duplicate\", track, name?}, "
		"{op: \"move\", track, to}. Types: particles, mesh, sound, events, force, collider, decal. A new track gets working "
		"defaults, except that a mesh track needs mesh.model and a sound track sound.file: set its properties next. "
		"Returns the tracks and any problems.",
		schemaOf(object({ kPathProperty, kSaveAsProperty,
			R"("ops": { "type": "array", "minItems": 1, "items": { "type": "object", "properties": {
				"op": { "type": "string", "enum": ["add", "remove", "duplicate", "move"] },
				"type": { "type": "string", "enum": ["particles", "mesh", "sound", "events", "force", "collider", "decal"] },
				"simulation": { "type": "string", "enum": ["free", "dynamic", "fluid"],
					"description": "For add, particles only: dynamic ones collide with each other, fluid ones flow. They need a collider to land on." },
				"track": { "type": ["integer", "string"] },
				"name": { "type": "string" },
				"start": { "type": "number" }, "end": { "type": "number" },
				"to": { "type": "integer", "description": "New index for move." } }, "required": ["op"] } })" }).c_str(),
			{ "path", "ops" }), false,
		[](const json& args, const Context&) {
			std::string path;
			Effect e = load(args, &path);
			if (!args.contains("ops") || !args["ops"].is_array() || args["ops"].empty())
				throw ToolError("\"ops\" is needed: a list of operations");
			json done = json::array();
			size_t n = 0;
			for (const json& op : args["ops"]) {
				const std::string where = "op " + std::to_string(++n) + ": ";
				try {
					const std::string kind = opt<std::string>(op, "op", "");
					if (kind == "add") {
						TrackType type;
						const std::string typeName = opt<std::string>(op, "type", "");
						if (!parse(typeName, type) || type == TrackType::BakedParticles)
							throw ToolError("type is one of particles, mesh, sound, events, force, collider, decal");
						ParticleSimulation simulation = ParticleSimulation::Free;
						if (op.contains("simulation")) {
							if (type != TrackType::Particles || !parse(opt<std::string>(op, "simulation", ""), simulation))
								throw ToolError("simulation is for particles, one of free, dynamic, fluid");
						}
						Track& t = simulation == ParticleSimulation::Free ? e.addTrack(type, opt<std::string>(op, "name", ""))
							: e.addParticles(simulation, opt<std::string>(op, "name", ""));
						if (op.contains("start")) t.start = std::max(0.f, finite(op, "start", t.start));
						if (op.contains("end")) t.end = finite(op, "end", t.end);
						else if (op.contains("start")) t.end = std::max(t.end, t.start + 0.1f);
						if (!(t.end > t.start))
							throw ToolError("a track ends after it starts");
						done.push_back({ { "added", t.name }, { "index", e.indexOf(t.id) }, { "type", typeName } });
					} else if (kind == "remove") {
						Track* t = trackOf(e, op);
						const std::string name = t->name;
						e.remove(t->id);
						done.push_back({ { "removed", name } });
					} else if (kind == "duplicate") {
						Track* copy = e.duplicate(trackOf(e, op)->id);
						if (!copy) throw ToolError("could not copy the track");
						if (op.contains("name")) copy->name = opt<std::string>(op, "name", copy->name);
						done.push_back({ { "added", copy->name }, { "index", e.indexOf(copy->id) } });
					} else if (kind == "move") {
						Track* t = trackOf(e, op);
						const int from = e.indexOf(t->id);
						const int to = opt<int>(op, "to", -1);
						if (to < 0 || to >= int(e.tracks.size()))
							throw ToolError("\"to\" goes from 0 to " + std::to_string(e.tracks.size() - 1));
						Track moved = std::move(e.tracks[size_t(from)]);
						e.tracks.erase(e.tracks.begin() + from);
						e.tracks.insert(e.tracks.begin() + to, std::move(moved));
						done.push_back({ { "moved", e.tracks[size_t(to)].name }, { "index", to } });
					} else {
						throw ToolError("op is one of add, remove, duplicate, move");
					}
				} catch (const ToolError& err) {
					throw ToolError(where + err.what());
				}
			}
			const std::string saved = save(e, args);
			return json{ { "saved", saved }, { "done", done }, { "tracks", inspect::describeEffect(e)["tracks"] },
				{ "problems", problemsOf(e, saved) } };
		} });

	list.push_back({ "edit_stages",
		"Replaces the effect's stages and saves. A stage is a named part of the timeline from its start to the next "
		"stage's start; a looping stage repeats until the game moves on (a held spell charge, say). An empty list "
		"makes one plain timeline.",
		schemaOf(object({ kPathProperty, kSaveAsProperty,
			R"("stages": { "type": "array", "items": { "type": "object", "properties": {
				"name": { "type": "string" }, "start": { "type": "number" }, "loop": { "type": "boolean" },
				"crossfade": { "type": "number", "description": "Seconds the end of a loop overlaps its start." } },
				"required": ["name", "start"] } })" }).c_str(),
			{ "path", "stages" }), false,
		[](const json& args, const Context&) {
			std::string path;
			Effect e = load(args, &path);
			if (!args.contains("stages") || !args["stages"].is_array())
				throw ToolError("\"stages\" is needed: a list of { name, start, loop?, crossfade? }");
			std::vector<Stage> stages;
			for (const json& s : args["stages"]) {
				if (!s.is_object() || !s.contains("start") || !s["start"].is_number())
					throw ToolError("a stage is { name, start, loop?, crossfade? }");
				Stage st;
				st.name = opt<std::string>(s, "name", "stage");
				st.start = std::max(0.f, finite(s, "start", 0.f));
				st.loop = opt<bool>(s, "loop", false);
				st.crossfade = std::max(0.f, finite(s, "crossfade", 0.f));
				stages.push_back(st);
			}
			e.stages = std::move(stages);
			e.settle();
			const std::string saved = save(e, args);
			return json{ { "saved", saved }, { "stages", inspect::describeEffect(e)["stages"] }, { "problems", problemsOf(e, saved) } };
		} });

	list.push_back({ "edit_events",
		"Replaces the events of an event track and saves. Events tell the game what happens when: {time, name, "
		"payload}, with time in seconds from the track's start.",
		schemaOf(object({ kPathProperty, kSaveAsProperty, kTrackProperty,
			R"("events": { "type": "array", "items": { "type": "object", "properties": {
				"time": { "type": "number" }, "name": { "type": "string" }, "payload": { "type": "string" } },
				"required": ["time", "name"] } })" }).c_str(),
			{ "path", "track", "events" }), false,
		[](const json& args, const Context&) {
			std::string path;
			Effect e = load(args, &path);
			Track* t = trackOf(e, args);
			auto* ev = t->as<EventTrackData>();
			if (!ev)
				throw ToolError("\"" + t->name + "\" is not an event track");
			if (!args.contains("events") || !args["events"].is_array())
				throw ToolError("\"events\" is needed: a list of { time, name, payload? }");
			std::vector<EventKey> events;
			for (const json& k : args["events"]) {
				if (!k.is_object() || !k.contains("time") || !k["time"].is_number())
					throw ToolError("an event is { time, name, payload? }");
				EventKey key;
				key.time = std::max(0.f, finite(k, "time", 0.f));
				key.name = opt<std::string>(k, "name", "event");
				key.payload = opt<std::string>(k, "payload", "");
				events.push_back(key);
			}
			std::stable_sort(events.begin(), events.end(), [](const EventKey& a, const EventKey& b) { return a.time < b.time; });
			ev->events = std::move(events);
			const std::string saved = save(e, args);
			return json{ { "saved", saved }, { "track", t->name }, { "events", ev->events.size() }, { "problems", problemsOf(e, saved) } };
		} });

	list.push_back({ "create_effect",
		"Writes a new, empty effect file. Add tracks with edit_tracks next.",
		schemaOf(object({ R"("path": { "type": "string", "description": "Where to write the new .fxeffect." })",
			R"("name": { "type": "string" })", R"("duration": { "type": "number", "description": "Seconds (default 3)." })",
			R"("loop": { "type": "boolean", "description": "Default true." })",
			R"("overwrite": { "type": "boolean", "description": "Replace an existing file (default false)." })" }).c_str(),
			{ "path" }), false,
		[](const json& args, const Context&) {
			const std::string path = text(args, "path");
			requireEffectName(path);
			if (fileExists(path) && !opt<bool>(args, "overwrite", false))
				throw ToolError(path + " exists; pass \"overwrite\": true to replace it");
			Effect e;
			e.name = opt<std::string>(args, "name", fs::path(path).stem().string());
			e.duration = std::clamp(opt<float>(args, "duration", 3.f), 0.05f, 600.f);
			e.loop = opt<bool>(args, "loop", true);
			std::error_code ec;
			if (fs::path(path).has_parent_path())
				fs::create_directories(fs::path(path).parent_path(), ec);
			std::string error;
			if (!saveEffect(path, e, error))
				throw ToolError("could not save " + path + ": " + error);
			json out = inspect::describeEffect(e);
			out["saved"] = path;
			return out;
		} });

	list.push_back({ "validate_effect",
		"Checks an effect: missing files, tracks that never play, stages out of order, events that cannot fire, and "
		"whatever the player fails to load when it runs the effect. No GPU needed.",
		schemaOf(object({ kPathProperty }).c_str(), { "path" }), true,
		[](const json& args, const Context&) {
			std::string path;
			const Effect e = load(args, &path);
			const json problems = problemsOf(e, path);
			size_t errors = 0;
			for (const json& p : problems) errors += p.value("severity", "") == "error";
			return json{ { "ok", errors == 0 }, { "errors", errors }, { "warnings", problems.size() - errors }, { "problems", problems } };
		} });

	list.push_back({ "simulate_effect",
		"Plays the effect once with no renderer: live particle counts over time, the peak and when it comes, the events "
		"fired in order, and what failed to load. A cheap way to check timing and particle budgets before drawing.",
		schemaOf(object({ kPathProperty, R"("fps": { "type": "integer", "description": "Simulation steps per second (default 30)." })" }).c_str(),
			{ "path" }), true,
		[](const json& args, const Context&) {
			std::string path;
			const Effect e = load(args, &path);
			return inspect::simulate(e, path, opt<int>(args, "fps", 30));
		} });

	list.push_back({ "bake_track",
		"Bakes a particle track into a .fxbake cache next to the effect (playback then costs no simulation), turns "
		"the track into a baked track and saves. Baking a baked track again re-simulates it from its source emitter.",
		schemaOf(object({ kPathProperty, kSaveAsProperty, kTrackProperty }).c_str(), { "path", "track" }), false,
		[](const json& args, const Context&) {
			std::string source;
			Effect e = load(args, &source);
			Track* t = trackOf(e, args);
			if (t->type() != TrackType::Particles && t->type() != TrackType::BakedParticles)
				throw ToolError("\"" + t->name + "\" is not a particle track");
			// the cache goes next to the file that is saved, which names it
			const std::string path = opt<std::string>(args, "save_as", source);
			requireEffectName(path);
			// a plain file name beside the effect, so a bake never writes elsewhere
			std::string cacheName;
			if (const auto* b = t->as<BakedParticleTrackData>(); b && !b->cacheFile.empty()) {
				const std::string name = fs::path(b->cacheFile).filename().string();
				if (name == b->cacheFile && name != "." && name != ".." && fs::path(name).extension() == ".fxbake")
					cacheName = name;
			}
			if (cacheName.empty())
				cacheName = fs::path(path).stem().string() + "_" + slug(t->name) + ".fxbake";
			AssetCache assets;
			assets.setBaseDir(directoryOf(source));
			std::string error;
			if (!bakeTrack(*t, directoryOf(path) + cacheName, cacheName, error, &e, &assets))
				throw ToolError("bake failed: " + error);
			std::string saveError;
			if (!saveEffect(path, e, saveError))
				throw ToolError("baked, but could not save " + path + ": " + saveError);
			return json{ { "saved", path }, { "track", t->name }, { "cache", directoryOf(path) + cacheName } };
		} });

	list.push_back({ "export_godot",
		"Bakes the effect for the Godot engine: particles as float textures a shader plays back, mesh tracks as .glb "
		"files with their clips baked into one animation, sounds, events and stages. Writes NAME.fxbaked and the files "
		"it names (textures/, models/, sounds/) into a folder of a Godot project that has the fxforge addon "
		"(godot/addons/fxforge). Nothing is simulated in Godot, so the effect plays there as it does here.",
		schemaOf(object({ kPathProperty,
			R"("out_dir": { "type": "string", "description": "The folder to write into, inside a Godot project." })",
			R"("name": { "type": "string", "description": "The bundle's file name without .fxbaked (default: the effect file's name)." })",
			R"("fps": { "type": "number", "description": "Frames kept per second (default 30; 60 for fast effects)." })",
			R"("full_float": { "type": "boolean", "description": "32-bit floats instead of 16: twice the size, for effects many metres wide." })" })
			.c_str(),
			{ "path", "out_dir" }), false,
		[](const json& args, const Context&) {
			std::string source;
			const Effect e = load(args, &source);
			const std::string dir = text(args, "out_dir");
			const std::string name = godotBundleName(opt<std::string>(args, "name", fs::path(source).stem().string()));
			GodotExportOptions options;
			options.fps = finite(args, "fps", options.fps);
			options.fullFloat = opt<bool>(args, "full_float", false);
			AssetCache assets;
			assets.setBaseDir(directoryOf(source));
			GodotBundle bundle;
			std::string error;
			if (!bakeForGodot(e, assets, name, options, bundle, error))
				throw ToolError("export failed: " + error);
			std::vector<std::string> written;
			if (!writeGodotBundle(bundle, dir, name, written, error))
				throw ToolError("export failed: " + error);
			json tracks = json::array();
			for (const json& t : bundle.manifest["tracks"]) {
				json row = { { "name", t["name"] }, { "type", t["type"] } };
				if (t.contains("slots")) row["slots"] = t["slots"];
				if (t.contains("data")) row["texture"] = { t["data"]["width"], t["data"]["height"] };
				if (t.contains("scene")) row["scene"] = t["scene"];
				if (t.contains("file")) row["file"] = t["file"];
				tracks.push_back(std::move(row));
			}
			std::error_code ec;
			const auto bytes = fs::file_size(written.front(), ec);
			return json{ { "bundle", written.front() }, { "bytes", ec ? 0 : bytes }, { "files", written },
				{ "tracks", tracks }, { "loops", bundle.manifest["regions"].size() }, { "warnings", bundle.warnings } };
		},
		true });

	list.push_back({ "get_schema",
		"What effects are made of: the track types, every property each type has (id, kind, range, options), the "
		"builtin particle textures and how values are written. Read it once before editing.",
		schemaOf("{}", {}), true,
		[](const json&, const Context&) { return inspect::schema(); } });

	list.push_back({ "render_frame",
		"Draws the effect at one time and returns the picture: how to see what an effect looks like. Runs offscreen "
		"(no window). The camera frames the whole effect unless one is given. For how it changes over time, use "
		"render_sheet instead.",
		schemaOf(object({ kPathProperty,
			R"("time": { "type": "number", "description": "Seconds into the effect (default: the middle)." })",
			R"("out": { "type": "string", "description": "Where to save the .png (default: a temporary file)." })" }).c_str(),
			{ "path" }, true), false,
		[](const json& args, const Context& ctx) {
			std::string path;
			load(args, &path);
			const std::string out = args.contains("out") && !args["out"].is_null() ? opt<std::string>(args, "out", "") : tempPicture(path, "frame");
			if (lowerExtension(out) != ".png")
				throw ToolError("\"out\" ends in .png");
			std::vector<std::string> argv = { "--screenshot", out };
			if (args.contains("time")) argv.insert(argv.end(), { "--time", number(opt<double>(args, "time", 0.0)) });
			viewArguments(args, argv, 800, 450);
			json result = reportSummary(play(ctx, path, argv));
			result["image"] = out;
			return result;
		} });

	list.push_back({ "render_sheet",
		"Draws the effect at several times into one picture, a contact sheet with each frame's time in its corner: "
		"the way to see an effect's whole life at a glance (build-up, peak, fade). Give the times, or a count of "
		"evenly spread frames. Also reports the particle count of every frame.",
		schemaOf(object({ kPathProperty,
			R"("times": { "type": "array", "items": { "type": "number" }, "description": "Seconds of each frame." })",
			R"("count": { "type": "integer", "description": "Number of evenly spread frames when no times are given (default 8, at most 64)." })",
			R"("columns": { "type": "integer", "description": "Frames per row (default: a square-ish grid)." })",
			R"("from": { "type": "number", "description": "Start of the span the count covers (default 0)." })",
			R"("duration": { "type": "number", "description": "Length of that span (default: to the effect's end)." })",
			R"("out": { "type": "string", "description": "Where to save the .png (default: a temporary file)." })" }).c_str(),
			{ "path" }, true), false,
		[](const json& args, const Context& ctx) {
			std::string path;
			load(args, &path);
			const std::string out = args.contains("out") && !args["out"].is_null() ? opt<std::string>(args, "out", "") : tempPicture(path, "sheet");
			if (lowerExtension(out) != ".png")
				throw ToolError("\"out\" ends in .png");
			std::vector<std::string> argv = { "--sheet", out };
			const auto times = opt<std::vector<double>>(args, "times", {});
			if (times.size() > 64)
				throw ToolError("a sheet holds at most 64 frames");
			if (!times.empty()) {
				std::string joined;
				for (double t : times) joined += (joined.empty() ? "" : ",") + number(t);
				argv.insert(argv.end(), { "--times", joined });
			} else {
				argv.insert(argv.end(), { "--count", std::to_string(std::clamp(opt<int>(args, "count", 8), 1, 64)) });
			}
			if (args.contains("columns")) argv.insert(argv.end(), { "--columns", std::to_string(opt<int>(args, "columns", 0)) });
			if (args.contains("from")) argv.insert(argv.end(), { "--from", number(opt<double>(args, "from", 0.0)) });
			if (args.contains("duration")) argv.insert(argv.end(), { "--duration", number(opt<double>(args, "duration", 0.0)) });
			viewArguments(args, argv, 400, 225);	// the size of one frame
			json result = reportSummary(play(ctx, path, argv));
			result["image"] = out;
			return result;
		} });

	list.push_back({ "render_video",
		"Records the effect playing, with its sound, to a video file for people to watch: .mov needs nothing else "
		"(Motion-JPEG with PCM sound); .mp4, .webm and .gif need ffmpeg installed; a folder or frame_%04d.png gives "
		"PNG frames. Looping stages play one lap each. Returns the file's path, not the video.",
		schemaOf(object({ kPathProperty,
			R"("out": { "type": "string", "description": "The video file to write, e.g. fireball.mov." })",
			R"("fps": { "type": "integer", "description": "Frames per second (default 30)." })",
			R"("from": { "type": "number", "description": "Where to start, in seconds (default 0)." })",
			R"("duration": { "type": "number", "description": "Seconds to record (default: to the effect's end; longer shows the loop)." })",
			R"("stage": { "type": "integer", "description": "Start at this stage (from 0) instead of \"from\"." })",
			R"("hold_stages": { "type": "boolean", "description": "Keep looping stages going round instead of one lap each." })",
			R"("mute": { "type": "boolean", "description": "No sound track." })" }).c_str(),
			{ "path", "out" }, true), false,
		[](const json& args, const Context& ctx) {
			std::string path;
			load(args, &path);
			const std::string out = text(args, "out");
			const std::string kind = VideoWriter::kindOf(out);
			if (kind.empty())
				throw ToolError("\"out\" is a .mov, .mp4, .webm, .mkv or .gif file, a folder/ or frame_%04d.png");
			std::vector<std::string> argv = { "--record", out, "--fps", std::to_string(std::clamp(opt<int>(args, "fps", 30), 1, 240)) };
			if (args.contains("from")) argv.insert(argv.end(), { "--from", number(opt<double>(args, "from", 0.0)) });
			if (args.contains("duration")) argv.insert(argv.end(), { "--duration", number(opt<double>(args, "duration", 0.0)) });
			if (args.contains("stage")) argv.insert(argv.end(), { "--stage", std::to_string(opt<int>(args, "stage", 0)) });
			if (opt<bool>(args, "hold_stages", false)) argv.push_back("--hold-stages");
			if (opt<bool>(args, "mute", false)) argv.push_back("--mute");
			viewArguments(args, argv, 960, 540);
			return reportSummary(play(ctx, path, argv));
		} });

	return list;
}

} // namespace

const std::vector<Tool>& tools()
{
	static const std::vector<Tool> list = [] {
		std::vector<Tool> all = build();
		// an effect written while a window has it open: the result says so
		for (Tool& t : all) {
			if (t.readOnly) continue;
			t.run = [run = std::move(t.run)](const json& args, const Context& ctx) {
				json out = run(args, ctx);
				noteOpenInEditor(out);
				return out;
			};
		}
		addLiveTools(all);
		// every tool that writes takes the path to write to, and replaces
		// what is there; so does an edit in an open window
		for (Tool& t : all) t.overwrites = !t.readOnly;
		return all;
	}();
	return list;
}

const Tool* findTool(const std::string& name)
{
	for (const Tool& t : tools())
		if (t.name == name) return &t;
	return nullptr;
}

std::string findPlayer(const char* argv0)
{
	std::error_code ec;
	if (const char* env = std::getenv("FXFORGE_PLAYER"); env && *env)
		return env;
#ifdef _WIN32
	const char* const name = "fxplay.exe";
#else
	const char* const name = "fxplay";
#endif
	const std::string dir = executableDir(argv0);
	if (!dir.empty()) {
		// next to fxtool, or in the build's per-configuration folder
		for (const fs::path& candidate : { fs::path(dir) / name, fs::path(dir) / ".." / name })
			if (fs::is_regular_file(candidate, ec))
				return candidate.string();
	}
	return findProgram("fxplay");
}

} // namespace fx::tool
