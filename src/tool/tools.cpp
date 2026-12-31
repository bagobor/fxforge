#include "tool/tools.h"

#include "core/assets.h"
#include "core/edits.h"
#include "core/godot_export.h"
#include "core/inspect.h"
#include "core/player.h"
#include "core/process.h"
#include "core/serialize.h"
#include "core/video.h"
#include "tool/live_tools.h"
#include "tool/study_tools.h"
#include "tool/support.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace fs = std::filesystem;

namespace fx::tool {

namespace {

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
			const std::vector<std::pair<uint32_t, std::string>> touched = setAll(e, args.value("edits", json()));
			json after = json::array();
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
		"{op: \"move\", track, to}. Types: particles, mesh, sound, events, force, collider, decal, ribbon, light. A new track gets working "
		"defaults, except that a mesh track needs mesh.model and a sound track sound.file: set its properties next. "
		"Returns the tracks and any problems.",
		schemaOf(object({ kPathProperty, kSaveAsProperty,
			R"("ops": { "type": "array", "minItems": 1, "items": { "type": "object", "properties": {
				"op": { "type": "string", "enum": ["add", "remove", "duplicate", "move"] },
				"type": { "type": "string", "enum": ["particles", "mesh", "sound", "events", "force", "collider", "decal", "ribbon", "light"] },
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
					std::string error;
					if (kind == "add") {
						const Track* t = edit::addTrack(e, op, error);
						if (!t) throw ToolError(error);
						done.push_back({ { "added", t->name }, { "index", e.indexOf(t->id) }, { "type", toString(t->type()) } });
					} else if (kind == "remove") {
						Track* t = trackOf(e, op);
						const std::string name = t->name;
						e.remove(t->id);
						done.push_back({ { "removed", name } });
					} else if (kind == "duplicate") {
						const Track* copy = edit::duplicateTrack(e, trackOf(e, op)->id, op, error);
						if (!copy) throw ToolError(error);
						done.push_back({ { "added", copy->name }, { "index", e.indexOf(copy->id) } });
					} else if (kind == "move") {
						const Track moved = *trackOf(e, op);
						if (!edit::moveTrack(e, moved.id, op.value("to", json()), error)) throw ToolError(error);
						done.push_back({ { "moved", moved.name }, { "index", e.indexOf(moved.id) } });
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
			std::string error;
			if (!edit::setStages(e, args.value("stages", json()), error))
				throw ToolError(error);
			const std::string saved = save(e, args);
			return json{ { "saved", saved }, { "stages", inspect::describeEffect(e)["stages"] }, { "problems", problemsOf(e, saved) } };
		} });

	list.push_back({ "edit_parameters",
		"Replaces the effect's parameters and saves. A parameter is an input the game sets while the effect plays, such "
		"as power or a team colour; its links say which track properties it acts on. A number's place between min and "
		"max gives from..to, which multiplies (the default), replaces or adds to the property. A color replaces or "
		"multiplies a colour. render_frame, render_sheet and render_video take \"parameters\" to try values.",
		schemaOf(object({ kPathProperty, kSaveAsProperty,
			R"("parameters": { "type": "array", "items": { "type": "object", "properties": {
				"name": { "type": "string" }, "type": { "type": "string", "enum": ["number", "color"] },
				"value": { "type": "number", "description": "The value until the game sets one (default max)." },
				"min": { "type": "number" }, "max": { "type": "number" },
				"color": { "type": "array", "items": { "type": "number" }, "minItems": 3, "maxItems": 3 },
				"links": { "type": "array", "items": { "type": "object", "properties": {
					"track": { "type": ["integer", "string"], "description": "Index, \"#id\" or name." },
					"property": { "type": "string", "description": "Property id, e.g. emitter.rate or track.tint." },
					"mode": { "type": "string", "enum": ["multiply", "replace", "add"] },
					"from": { "type": "number", "description": "What min gives (default 0)." },
					"to": { "type": "number", "description": "What max gives (default 1)." } }, "required": ["track", "property"] } } },
				"required": ["name"] } })" }).c_str(),
			{ "path", "parameters" }), false,
		[](const json& args, const Context&) {
			std::string path;
			Effect e = load(args, &path);
			std::string error;
			if (!edit::setParameters(e, args.value("parameters", json()), error))
				throw ToolError(error);
			const std::string saved = save(e, args);
			return json{ { "saved", saved }, { "parameters", inspect::describeEffect(e).value("parameters", json::array()) }, { "problems", problemsOf(e, saved) } };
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
			std::string error;
			if (!edit::setEvents(*t, args.value("events", json()), error))
				throw ToolError(error);
			const std::string saved = save(e, args);
			return json{ { "saved", saved }, { "track", t->name }, { "events", t->as<EventTrackData>()->events.size() }, { "problems", problemsOf(e, saved) } };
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
			const std::string out = pictureOut(args, path, "frame");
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
			const std::string out = pictureOut(args, path, "sheet");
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
		addStudyTools(all);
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
