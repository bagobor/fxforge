// fxtool: reads, checks and changes .fxeffect files from the command line,
// with no GPU and no window, and serves the same tools to AI agents over the
// Model Context Protocol (fxtool mcp).
//
// Every command is one of the tools in tools.cpp. `fxtool call TOOL JSON`
// runs any of them with JSON arguments; the commands below are shorter ways
// to say the common ones. Results are JSON on stdout, except `info`, `props`,
// `validate` and `cost`, which print tables unless --json is given.

#include "core/version.h"
#include "tool/tools.h"

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

using fx::tool::json;

namespace {

void usage()
{
	std::cout <<
		"usage: fxtool COMMAND ...\n"
		"\n"
		"look:\n"
		"  info FILE                     the effect at a glance: stages, tracks, problems\n"
		"  props FILE [TRACK] [MATCH]    properties of a track (or of the effect) with\n"
		"                                their values; MATCH keeps ids containing it\n"
		"  get FILE TRACK ID             one property's value\n"
		"  validate FILE...              check for missing files and other problems\n"
		"  simulate FILE                 play it with no renderer: particle counts, events\n"
		"  list [DIR]                    the .fxeffect files under a folder\n"
		"  schema                        every track type and property there is\n"
		"\n"
		"change (the file is saved; -o OUT writes a copy instead):\n"
		"  new FILE [NAME]               a new, empty effect\n"
		"  set FILE TRACK ID VALUE [ID VALUE]...\n"
		"                                set properties; VALUE is JSON (12, true, \"dot\",\n"
		"                                [1,0.5,0], {\"keys\":[[0,1],[1,0,\"smooth\"]]}) or\n"
		"                                plain text\n"
		"  add FILE TYPE [NAME]          add a track: particles, mesh, sound, events,\n"
		"                                force, collider, decal,\n"
		"                                ribbon, light\n"
		"  remove FILE TRACK             delete a track\n"
		"  duplicate FILE TRACK [NAME]   copy a track\n"
		"  bake FILE TRACK               bake a particle track into a cache\n"
		"\n"
		"export:\n"
		"  export-godot FILE DIR [FPS]   bake the effect for Godot into a project folder\n"
		"                                (played by the addon in godot/addons/fxforge)\n"
		"\n"
		"draw (these run fxplay --headless; fxplay has more options):\n"
		"  frame FILE OUT.png [TIME]     a still\n"
		"  sheet FILE OUT.png [COUNT]    a contact sheet of the effect over time\n"
		"  video FILE OUT.mov            a video with sound (.mp4/.webm/.gif need ffmpeg)\n"
		"  compare A B OUT.png [TIME]... two effects, or an effect and a picture: one above\n"
		"                                the other with their difference, and numbers\n"
		"  variants FILE OUT.png TRACK ID VALUE...\n"
		"                                the effect with each VALUE of one property\n"
		"  cost FILE [METRIC LIMIT]...   what it takes to play: GPU and CPU time, particles,\n"
		"                                draw calls, fill, memory; exits 1 over a LIMIT\n"
		"\n"
		"everything:\n"
		"  tools                         the tools and what they take\n"
		"  call TOOL 'JSON'              run any tool with JSON arguments\n"
		"  mcp                           serve the tools over MCP on stdin/stdout\n"
		"\n"
		"TRACK is an index (from 0), #id or a name; use \"effect\" (or -) for the effect's\n"
		"own properties. Options: --json (machine-readable output everywhere),\n"
		"-o OUT, --version, --help.\n"
		"exit codes: 0 done, 1 failed (validate: problems found; cost: over a limit),\n"
		"2 bad arguments\n";
}

/// A track argument as the tools take it: a name, "#id", or an index as its
/// digits (the tools read a string of digits as an index); null for the
/// effect itself.
json trackArg(const std::string& s)
{
	if (s == "-" || s == "effect")
		return nullptr;
	return s;
}

/// JSON if it parses as JSON, else the text itself.
json valueArg(const std::string& s)
{
	const json v = json::parse(s, nullptr, false);
	return v.is_discarded() ? json(s) : v;
}

std::string show(const json& v)
{
	if (v.is_string()) return v.get<std::string>();
	return v.dump(-1, ' ', false, json::error_handler_t::replace);
}

void printInfo(const json& r)
{
	std::printf("%s  (%s)\n", r.value("name", "").c_str(), r.value("path", "").c_str());
	std::printf("  %g s, %s", r.value("duration", 0.0), r.value("loop", false) ? "loops" : "plays once");
	if (r.value("loopCrossfade", 0.0) > 0.0) std::printf(", crossfade %g s", r.value("loopCrossfade", 0.0));
	if (const auto glow = r.find("glow"); glow != r.end()) std::printf(", glow %g", glow->value("strength", 0.0));
	std::printf("\n");
	if (!r["stages"].empty()) {
		std::printf("stages:\n");
		for (const json& s : r["stages"])
			std::printf("  %-2d %-18s %6g - %-6g%s\n", s.value("index", 0), s.value("name", "").c_str(), s.value("start", 0.0),
				s.value("end", 0.0), s.value("loop", false) ? "  loops" : "");
	}
	std::printf("tracks:\n");
	for (const json& t : r["tracks"]) {
		std::string detail;
		for (const auto& [key, value] : t.items()) {
			if (key == "index" || key == "id" || key == "name" || key == "type" || key == "enabled" || key == "start" || key == "end")
				continue;
			if (key == "events") {
				detail += " events=" + std::to_string(value.size());
				continue;
			}
			detail += " " + key + "=" + show(value);
		}
		std::printf("  %-2d %-18s %-9s %6g - %-6g%s%s\n", t.value("index", 0), t.value("name", "").c_str(),
			t.value("type", "").c_str(), t.value("start", 0.0), t.value("end", 0.0), t.value("enabled", true) ? "" : "  (off)",
			detail.c_str());
	}
}

size_t printProblems(const json& problems)
{
	size_t errors = 0;
	for (const json& p : problems) {
		const bool error = p.value("severity", "") == "error";
		errors += error;
		std::printf("  %-7s %s%s%s\n", error ? "error" : "warning", p.contains("track") ? (p.value("track", "") + ": ").c_str() : "",
			p.value("message", "").c_str(), "");
	}
	return errors;
}

void printProps(const json& r)
{
	if (r["track"].is_object())
		std::printf("%s (%s, track %d)\n", r["track"].value("name", "").c_str(), r["track"].value("type", "").c_str(),
			r["track"].value("index", 0));
	for (const json& p : r["properties"]) {
		std::string notes;
		if (p.contains("min") || p.contains("max"))
			notes += "  [" + (p.contains("min") ? show(p["min"]) : std::string("")) + " .. " + (p.contains("max") ? show(p["max"]) : std::string("")) + "]";
		if (p.contains("options")) {
			notes += "  one of:";
			for (const json& o : p["options"]) notes += " " + show(o);
		}
		if (p.value("over", "") == "life") notes += "  over life";
		std::printf("  %-28s %-12s %s%s\n", p.value("id", "").c_str(), p.value("kind", "").c_str(),
			p.contains("value") ? show(p["value"]).c_str() : "", notes.c_str());
	}
}

void printCost(const json& r)
{
	std::printf("%s, %dx%d, %d frames from %g s at %d fps\n", r.value("gpu", "").c_str(), r.value("width", 0),
		r.value("height", 0), r.value("frames", 0), r.value("from", 0.0), r.value("fps", 0));
	std::printf("  %-12s %10s %10s %10s %8s\n", "", "mean", "p95", "max", "at");
	for (const char* key : { "gpuMs", "gpuRelative", "cpuMs", "particles", "drawCalls", "triangles", "fill", "overdraw" }) {
		const json& m = r[key];
		std::printf("  %-12s %10.6g %10.6g %10.6g %6.2f s\n", key, m.value("mean", 0.0), m.value("p95", 0.0), m.value("max", 0.0), m.value("at", 0.0));
	}
	if (r.contains("glowGpuMs")) std::printf("  %-12s %10.4g\n", "glowGpuMs", r.value("glowGpuMs", 0.0));
	for (const char* key : { "textureMB", "modelMB" }) std::printf("  %-12s %10.4g\n", key, r.value(key, 0.0));
	std::printf("tracks:%26s %10s %10s %10s\n", "GPU ms", "particles", "triangles", "fill");
	for (const json& t : r["tracks"])
		std::printf("  %-20s %10.4g %10d %10d %10s\n", t.value("track", "").c_str(), t.value("gpuMsAtWorst", 0.0), t.value("particles", 0),
			t.value("triangles", 0), t["fill"].is_null() ? "?" : show(t["fill"]).c_str());
	if (r.contains("fillLeavesOut")) std::printf("fill and overdraw leave out what the GPU solves: %s\n", show(r["fillLeavesOut"]).c_str());
	if (r.contains("note")) std::printf("note: %s\n", r.value("note", "").c_str());
	if (!r.contains("budget")) return;
	std::printf("budget:\n");
	for (const json& b : r["budget"])
		std::printf("  %-12s %10.6g of %-10.6g %s\n", b.value("metric", "").c_str(), b.value("value", 0.0), b.value("limit", 0.0),
			b.value("ok", false) ? "ok" : "OVER");
}

} // namespace

int main(int argc, char** argv)
{
	std::vector<std::string> args;
	bool asJson = false;
	std::string saveAs;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--json") asJson = true;
		else if (a == "-o" && i + 1 < argc) saveAs = argv[++i];
		else if (a == "-h" || a == "--help") {
			usage();
			return 0;
		} else if (a == "--version") {
			std::cout << "fxtool " FXFORGE_VERSION "\n";
			return 0;
		} else args.push_back(a);
	}
	if (args.empty()) {
		usage();
		return 2;
	}
	const std::string command = args[0];
	args.erase(args.begin());

	fx::tool::Context ctx;
	ctx.player = fx::tool::findPlayer(argv[0]);

	auto bad = [&](const std::string& message) {
		std::cerr << "fxtool: " << message << " (see fxtool --help)\n";
		return 2;
	};
	auto need = [&](size_t n) { return args.size() >= n; };

	if (command == "mcp")
		return fx::tool::serveMcp(ctx);

	if (command == "tools") {
		if (asJson) {
			json list = json::array();
			for (const fx::tool::Tool& t : fx::tool::tools())
				list.push_back({ { "name", t.name }, { "description", t.description }, { "inputSchema", t.inputSchema } });
			std::cout << list.dump(2, ' ', false, json::error_handler_t::replace) << "\n";
			return 0;
		}
		for (const fx::tool::Tool& t : fx::tool::tools()) {
			std::string takes;
			for (const auto& [key, value] : t.inputSchema["properties"].items()) {
				const auto& required = t.inputSchema["required"];
				const bool must = std::find(required.begin(), required.end(), key) != required.end();
				takes += " " + (must ? key : "[" + key + "]");
			}
			std::printf("%s%s\n    %s\n", t.name.c_str(), takes.c_str(), t.description.c_str());
		}
		return 0;
	}

	// each command becomes a tool call
	std::string tool;
	json input = json::object();
	if (command == "call") {
		if (!need(1)) return bad("call takes a tool name and its JSON arguments");
		tool = args[0];
		if (need(2)) {
			input = json::parse(args[1], nullptr, false);
			if (!input.is_object()) return bad("the arguments must be a JSON object, e.g. '{\"path\": \"a.fxeffect\"}'");
		}
		asJson = true;
	} else if (command == "info") {
		if (!need(1)) return bad("info takes a file");
		tool = "describe_effect";
		input = { { "path", args[0] } };
	} else if (command == "props") {
		if (!need(1)) return bad("props takes a file and a track");
		tool = "get_properties";
		input = { { "path", args[0] } };
		if (need(2)) input["track"] = trackArg(args[1]);
		if (need(3)) input["match"] = args[2];
	} else if (command == "get") {
		if (!need(3)) return bad("get takes a file, a track and a property id");
		tool = "get_properties";
		input = { { "path", args[0] }, { "track", trackArg(args[1]) }, { "ids", { args[2] } } };
	} else if (command == "validate") {
		if (!need(1)) return bad("validate takes one or more files");
		tool = "validate_effect";
	} else if (command == "simulate") {
		if (!need(1)) return bad("simulate takes a file");
		tool = "simulate_effect";
		input = { { "path", args[0] } };
		asJson = true;
	} else if (command == "list") {
		tool = "list_effects";
		if (need(1)) input["dir"] = args[0];
		asJson = true;
	} else if (command == "schema") {
		tool = "get_schema";
		asJson = true;
	} else if (command == "new") {
		if (!need(1)) return bad("new takes a file");
		tool = "create_effect";
		input = { { "path", args[0] } };
		if (need(2)) input["name"] = args[1];
		asJson = true;
	} else if (command == "set") {
		if (!need(4) || (args.size() - 2) % 2 != 0) return bad("set takes a file, a track, then ID VALUE pairs");
		tool = "set_properties";
		// A text property takes what was typed, also when that reads as
		// JSON (a track called 7, an effect called true): the kinds say
		// which properties those are. A bad file or track is reported by the
		// edit itself.
		json kinds = json::object();
		try {
			if (const fx::tool::Tool* get = fx::tool::findTool("get_properties")) {
				const json have = get->run({ { "path", args[0] }, { "track", trackArg(args[1]) } }, ctx);
				for (const json& p : have["properties"]) kinds[p.value("id", "")] = p.value("kind", "");
			}
		} catch (const std::exception&) {
		}
		json edits = json::array();
		for (size_t i = 2; i + 1 < args.size(); i += 2) {
			json value = valueArg(args[i + 1]);
			if (kinds.value(args[i], "") == "text" && !value.is_string())
				value = args[i + 1];
			edits.push_back({ { "track", trackArg(args[1]) }, { "id", args[i] }, { "value", std::move(value) } });
		}
		input = { { "path", args[0] }, { "edits", edits } };
		asJson = true;
	} else if (command == "add" || command == "remove" || command == "duplicate") {
		if (!need(2)) return bad(command + " takes a file and a " + (command == "add" ? "track type" : "track"));
		tool = "edit_tracks";
		json op = { { "op", command } };
		if (command == "add") op["type"] = args[1];
		else op["track"] = trackArg(args[1]);
		if (need(3)) op["name"] = args[2];
		input = { { "path", args[0] }, { "ops", { op } } };
		asJson = true;
	} else if (command == "bake") {
		if (!need(2)) return bad("bake takes a file and a track");
		tool = "bake_track";
		input = { { "path", args[0] }, { "track", trackArg(args[1]) } };
		asJson = true;
	} else if (command == "export-godot") {
		if (!need(2)) return bad("export-godot takes a file and a folder to write into");
		tool = "export_godot";
		input = { { "path", args[0] }, { "out_dir", args[1] } };
		if (need(3)) input["fps"] = valueArg(args[2]);
		asJson = true;
	} else if (command == "frame") {
		if (!need(2)) return bad("frame takes a file and a .png to write");
		tool = "render_frame";
		input = { { "path", args[0] }, { "out", args[1] }, { "width", 1280 }, { "height", 720 } };
		if (need(3)) input["time"] = valueArg(args[2]);
		asJson = true;
	} else if (command == "sheet") {
		if (!need(2)) return bad("sheet takes a file and a .png to write");
		tool = "render_sheet";
		input = { { "path", args[0] }, { "out", args[1] } };
		if (need(3)) input["count"] = valueArg(args[2]);
		asJson = true;
	} else if (command == "video") {
		if (!need(2)) return bad("video takes a file and a video file to write");
		tool = "render_video";
		input = { { "path", args[0] }, { "out", args[1] } };
		asJson = true;
	} else if (command == "compare") {
		if (!need(3)) return bad("compare takes two files and a .png to write");
		tool = "compare_effects";
		input = { { "path", args[0] }, { "with", args[1] }, { "out", args[2] } };
		for (size_t i = 3; i < args.size(); ++i) input["times"].push_back(valueArg(args[i]));
		asJson = true;
	} else if (command == "variants") {
		if (!need(5)) return bad("variants takes a file, a .png to write, a track, a property id and its values");
		tool = "render_variants";
		json values = json::array();
		for (size_t i = 4; i < args.size(); ++i) values.push_back(valueArg(args[i]));
		input = { { "path", args[0] }, { "out", args[1] }, { "vary", { { "track", trackArg(args[2]) }, { "id", args[3] }, { "values", values } } } };
		asJson = true;
	} else if (command == "cost") {
		if (!need(1) || args.size() % 2 == 0) return bad("cost takes a file, then METRIC LIMIT pairs");
		tool = "effect_cost";
		input = { { "path", args[0] } };
		for (size_t i = 1; i + 1 < args.size(); i += 2) input["budget"][args[i]] = valueArg(args[i + 1]);
	} else {
		return bad("unknown command \"" + command + "\"");
	}
	const fx::tool::Tool* t = fx::tool::findTool(tool);
	if (!t)
		return bad("no tool called \"" + tool + "\" (fxtool tools lists them)");
	if (!saveAs.empty()) {
		// only a command that changes an effect can write a copy instead
		if (!t->inputSchema["properties"].contains("save_as"))
			return bad("-o does not go with " + command + (command == "call" ? " " + tool : ""));
		input["save_as"] = saveAs;
	}

	try {
		if (command == "validate") {
			// several files, one verdict
			bool allOk = true;
			json all = json::array();
			for (const std::string& file : args) {
				// a file that cannot be read is that file's problem: the
				// others are still checked
				json r;
				try {
					r = t->run({ { "path", file } }, ctx);
				} catch (const fx::tool::ToolError& e) {
					r = { { "ok", false }, { "errors", 1 }, { "warnings", 0 },
						{ "problems", { { { "severity", "error" }, { "message", e.what() } } } } };
				}
				allOk = allOk && r.value("ok", false);
				if (asJson) {
					r["path"] = file;
					all.push_back(std::move(r));
					continue;
				}
				std::printf("%s: %s\n", file.c_str(), r["problems"].empty() ? "ok" : r.value("ok", false) ? "ok, with warnings" : "problems");
				printProblems(r["problems"]);
			}
			if (asJson) std::cout << (all.size() == 1 ? all[0] : all).dump(2, ' ', false, json::error_handler_t::replace) << "\n";
			return allOk ? 0 : 1;
		}
		const json result = t->run(input, ctx);
		if (asJson) {
			std::cout << result.dump(2, ' ', false, json::error_handler_t::replace) << "\n";
		} else if (command == "info") {
			printInfo(result);
			if (!result["problems"].empty()) {
				std::printf("problems:\n");
				printProblems(result["problems"]);
			}
		} else if (command == "props") {
			printProps(result);
		} else if (command == "get") {
			std::cout << show(result["properties"][0].value("value", json())) << "\n";
		} else if (command == "cost") {
			printCost(result);
		}
		if (command == "cost" && !result.value("withinBudget", true)) return 1;
	} catch (const fx::tool::ToolError& e) {
		if (asJson && command == "call") std::cout << json{ { "error", e.what() } }.dump(2, ' ', false, json::error_handler_t::replace) << "\n";
		std::cerr << "fxtool: " << e.what() << "\n";
		return 1;
	} catch (const std::exception& e) {
		std::cerr << "fxtool: internal error: " << e.what() << "\n";
		return 1;
	}
	return 0;
}
