#include "tool/study_tools.h"

#include "core/assets.h"
#include "core/inspect.h"
#include "core/picture.h"
#include "core/serialize.h"
#include "core/video.h"
#include "tool/support.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace fs = std::filesystem;

namespace fx::tool {

namespace {

/// How much brighter the difference picture is than the difference.
constexpr float kGain = 4.f;

/// Files a tool makes on the way, gone when it is done.
struct Scratch {
	std::vector<std::string> paths;
	~Scratch()
	{
		std::error_code ec;
		for (const std::string& p : paths) fs::remove_all(p, ec);
	}
	std::string add(std::string path)
	{
		paths.push_back(path);
		return path;
	}
};

struct Stills {
	std::vector<Picture> frames;
	json report;
};

std::string joined(const std::vector<double>& times)
{
	std::string out;
	for (double t : times) out += (out.empty() ? "" : ",") + number(t);
	return out;
}

/// The effect at some times, each a picture of its own.
Stills stills(const Context& ctx, const std::string& path, const std::vector<double>& times, std::vector<std::string> view,
	Scratch& scratch)
{
	view.insert(view.end(), { "--stills", scratch.add(tempFile(path, "stills", "")), "--times", joined(times) });
	Stills out;
	out.report = play(ctx, path, std::move(view));
	std::string error;
	for (const json& file : out.report["outputs"][0]["files"]) {
		Picture p;
		if (!loadPicture(file.get<std::string>(), p, error)) throw ToolError(error);
		out.frames.push_back(std::move(p));
	}
	if (out.frames.size() != times.size())
		throw ToolError("fxplay drew " + std::to_string(out.frames.size()) + " of " + std::to_string(times.size()) + " frames");
	return out;
}

/// A later run's view: the camera the first one ended up with.
json sameCamera(const json& args, const json& report)
{
	json view = args;
	view["camera"] = report["camera"];
	for (const char* framing : { "yaw", "pitch", "zoom" }) view.erase(framing);
	return view;
}

/// "times", or "time", or `count` spread over "from" and "duration" as a
/// sheet does it.
std::vector<double> timesOf(const json& args, const Effect& effect, int count, size_t most)
{
	std::vector<double> times = opt<std::vector<double>>(args, "times", {});
	if (times.empty() && args.contains("time") && !args["time"].is_null())
		times.push_back(opt<double>(args, "time", 0.0));
	if (times.empty()) {
		const int n = opt<int>(args, "count", count);
		if (n < 1 || size_t(n) > most) throw ToolError("\"count\" goes from 1 to " + std::to_string(most));
		const double from = opt<double>(args, "from", 0.0);
		const double span = opt<double>(args, "duration", std::max(0.0, double(effect.duration) - from));
		for (int i = 0; i < n; ++i) times.push_back(inspect::tidy(float(from + span * (i + 0.5) / n)));
	}
	if (times.size() > most) throw ToolError("at most " + std::to_string(most) + " times");
	return times;
}

std::string seconds(double t)
{
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%.2fs", t);
	return buf;
}

double percent(float share) { return std::round(double(share) * 1e4) / 1e2; }
double hundredths(float v) { return std::round(double(v) * 100.0) / 100.0; }

json colour(const float (&c)[3]) { return { std::lround(c[0]), std::lround(c[1]), std::lround(c[2]) }; }

json numbersOf(const PictureDifference& d)
{
	json out = { { "changedPercent", percent(d.changed) }, { "mean", hundredths(d.mean) }, { "rms", hundredths(d.rms) },
		{ "blurredRms", hundredths(d.blurredRms) } };
	if (d.boxW > 0) out["changedBox"] = { d.boxX, d.boxY, d.boxW, d.boxH };
	return out;
}

SheetFrame framed(const Picture& p, std::string label) { return { p.rgba, p.width, p.height, std::move(label) }; }

void writeSheet(const std::vector<SheetFrame>& frames, int columns, const std::string& out)
{
	std::vector<uint8_t> rgba;
	uint32_t w = 0, h = 0;
	if (!composeSheet(frames, columns, rgba, w, h))
		throw ToolError("the sheet is larger than " + std::to_string(kMaxPictureSide) + " pixels: ask for smaller or fewer frames");
	if (!writePng(out, rgba, w, h))
		throw ToolError("could not write " + out);
}

bool isPicture(const std::string& path)
{
	const std::string ext = lowerExtension(path);
	return ext == ".png" || ext == ".jpg" || ext == ".jpeg";
}

Effect open(const std::string& path)
{
	return load(json{ { "path", path } });
}

// ---- compare ---------------------------------------------------------------------

json compareRun(const json& args, const Context& ctx)
{
	const std::string pathA = text(args, "path"), pathB = text(args, "with");
	const bool drawnA = !isPicture(pathA), drawnB = !isPicture(pathB);
	Effect a, b;
	Picture fixedA, fixedB;
	std::string error;
	if (drawnA) a = open(pathA);
	else if (!loadPicture(pathA, fixedA, error)) throw ToolError(error);
	if (drawnB) b = open(pathB);
	else if (!loadPicture(pathB, fixedB, error)) throw ToolError(error);
	const std::string out = pictureOut(args, drawnA ? pathA : pathB, "compare");

	std::vector<double> times;
	json view = args;
	int width = 400, height = 225;
	if (!drawnA || !drawnB) {
		// one picture has one time, and gives the frame its shape
		const Picture& given = drawnA ? fixedB : fixedA;
		const std::vector<double> asked = opt<std::vector<double>>(args, "times", {});
		if (asked.size() > 1 || args.contains("count"))
			throw ToolError("a picture is compared at one time, not several");
		width = opt<int>(args, "width", int(std::min(given.width, 640u)));
		if (width < 16 || width > 4096) throw ToolError("width goes from 16 to 4096");
		height = std::clamp(int(std::lround(double(width) * given.height / given.width)), 16, 4096);
		view["width"] = width;
		view["height"] = height;
		if (drawnA || drawnB) {
			const Effect& e = drawnA ? a : b;
			times = { asked.empty() ? opt<double>(args, "time", double(e.duration) * 0.5) : asked[0] };
		} else {
			times = { 0.0 };
			const double shapeA = double(fixedA.width) / fixedA.height, shapeB = double(fixedB.width) / fixedB.height;
			if (std::abs(shapeA / shapeB - 1.0) > 0.02)
				throw ToolError("the pictures have different shapes: " + std::to_string(fixedA.width) + "x" + std::to_string(fixedA.height)
					+ " and " + std::to_string(fixedB.width) + "x" + std::to_string(fixedB.height));
		}
	} else {
		times = timesOf(args, a, 4, 16);
	}

	Scratch scratch;
	Stills left, right;
	auto draw = [&](const std::string& path, const json& from) {
		std::vector<std::string> argv;
		viewArguments(from, argv, width, height);
		return stills(ctx, path, times, std::move(argv), scratch);
	};
	if (drawnA) left = draw(pathA, view);
	else left.frames = { resized(fixedA, uint32_t(width), uint32_t(height)) };
	if (drawnB) right = draw(pathB, drawnA ? sameCamera(view, left.report) : view);
	else right.frames = { resized(fixedB, uint32_t(width), uint32_t(height)) };

	const bool still = !drawnA && !drawnB;
	json frames = json::array();
	std::vector<SheetFrame> rowA, rowB, rowDiff;
	PictureDifference total;
	const float share = 1.f / float(times.size());
	bool identical = true;
	for (size_t i = 0; i < times.size(); ++i) {
		const PictureDifference d = compare(left.frames[i], right.frames[i]);
		json row = numbersOf(d);
		if (!still) row["time"] = times[i];
		row["meanColorA"] = colour(d.meanA);
		row["meanColorB"] = colour(d.meanB);
		if (drawnA) row["particlesA"] = left.report["outputs"][0]["particles"][i];
		if (drawnB) row["particlesB"] = right.report["outputs"][0]["particles"][i];
		frames.push_back(std::move(row));
		identical = identical && d.mean == 0.f;
		total.changed += d.changed * share;
		total.mean += d.mean * share;
		total.rms += d.rms * share;
		total.blurredRms += d.blurredRms * share;
		const std::string at = still ? "" : " " + seconds(times[i]);
		rowA.push_back(framed(left.frames[i], "A" + at));
		rowB.push_back(framed(right.frames[i], "B" + at));
		rowDiff.push_back(framed(differencePicture(left.frames[i], right.frames[i], kGain), "difference x4"));
	}
	// A over B over their difference, a column for each time; one time reads
	// better in a row
	std::vector<SheetFrame> cells = std::move(rowA);
	cells.insert(cells.end(), std::make_move_iterator(rowB.begin()), std::make_move_iterator(rowB.end()));
	cells.insert(cells.end(), std::make_move_iterator(rowDiff.begin()), std::make_move_iterator(rowDiff.end()));
	writeSheet(cells, times.size() == 1 ? 3 : int(times.size()), out);

	json result = { { "a", pathA }, { "b", pathB }, { "identical", identical }, { "overall", numbersOf(total) }, { "frames", std::move(frames) },
		{ "image", out } };
	if (drawnA || drawnB) {
		const json& report = drawnA ? left.report : right.report;
		result["camera"] = report["camera"];
		result["renderer"] = report["renderer"];
	}
	if (drawnA && drawnB) result["edits"] = inspect::difference(a, b);
	json problems = json::array();
	for (const auto& [side, s] : { std::pair<const char*, const Stills*>{ "a", &left }, { "b", &right } })
		for (json p : s->report.is_object() ? s->report.value("problems", json::array()) : json::array()) {
			p["in"] = side;
			problems.push_back(std::move(p));
		}
	if (!problems.empty()) result["problems"] = std::move(problems);
	return result;
}

// ---- variants --------------------------------------------------------------------

std::string shortValue(const json& value)
{
	return value.is_string() ? value.get<std::string>() : value.is_number_float() ? number(inspect::tidy(value.get<float>())) : value.dump();
}

json variantsRun(const json& args, const Context& ctx)
{
	std::string path;
	const Effect base = load(args, &path);
	const std::string out = pictureOut(args, path, "variants");

	struct Variant {
		std::string label;
		json edits;
		Effect effect;
	};
	std::vector<Variant> variants;
	const bool listed = args.contains("variants") && !args["variants"].is_null(), varied = args.contains("vary") && !args["vary"].is_null();
	if (listed == varied)
		throw ToolError("give \"vary\" (one property at several values) or \"variants\" (lists of edits)");
	if (opt<bool>(args, "base", true)) variants.push_back({ "as it is", json::array(), base });
	const size_t own = variants.size();
	if (varied) {
		const json& vary = args["vary"];
		if (!vary.is_object() || !vary.contains("values") || !vary["values"].is_array() || vary["values"].empty())
			throw ToolError("\"vary\" is { track?, id, values: [...] }");
		const std::string id = text(vary, "id");
		const std::string shortId = id.substr(id.rfind('.') + 1);
		for (const json& value : vary["values"]) {
			json edit = { { "id", id }, { "value", value } };
			if (vary.contains("track")) edit["track"] = vary["track"];
			variants.push_back({ shortId + " " + shortValue(value), json::array({ edit }), base });
		}
	} else {
		if (!args["variants"].is_array() || args["variants"].empty())
			throw ToolError("\"variants\" is a list of { name?, edits: [{ track?, id, value }] }");
		for (const json& v : args["variants"]) {
			if (!v.is_object()) throw ToolError("a variant is { name?, edits: [{ track?, id, value }] }");
			variants.push_back({ opt<std::string>(v, "name", "variant " + std::to_string(variants.size() - own + 1)),
				v.value("edits", json()), base });
		}
	}
	std::vector<double> times;
	Effect tried = base;
	const Track* track = varied && !args.contains("time") && !args.contains("times") ? optionalTrack(tried, args["vary"]) : nullptr;
	if (track) times = { inspect::tidy((track->start + std::min(track->end, base.duration)) * 0.5f) };	// where it plays
	else times = timesOf(args, base, 1, 8);
	if (variants.size() * times.size() > 64)
		throw ToolError("a sheet holds at most 64 frames: " + std::to_string(variants.size()) + " variants at " + std::to_string(times.size())
			+ " times are too many");
	for (size_t i = own; i < variants.size(); ++i) {
		try {
			setAll(variants[i].effect, variants[i].edits);
			variants[i].effect.settle();
		} catch (const ToolError& e) {
			throw ToolError("\"" + variants[i].label + "\": " + e.what());
		}
	}

	Scratch scratch;
	const std::string assets = directoryOf(path);
	json rows = json::array();
	std::vector<SheetFrame> cells;
	std::vector<Picture> first;
	json view = args, camera, renderer;
	for (const Variant& v : variants) {
		// a copy elsewhere, looking its files up where the effect is
		const std::string copy = scratch.add(tempFile(path, "variant", ".fxeffect"));
		std::string error;
		if (!saveEffect(copy, v.effect, error)) throw ToolError("could not write " + copy + ": " + error);
		std::vector<std::string> argv = { "--assets", assets.empty() ? "." : assets };
		viewArguments(view, argv, 400, 225);
		Stills s = stills(ctx, copy, times, std::move(argv), scratch);
		json row = { { "name", v.label }, { "edits", v.edits }, { "particles", s.report["outputs"][0]["particles"] } };
		if (!s.report.value("problems", json::array()).empty()) row["problems"] = s.report["problems"];
		if (first.empty()) {
			view = sameCamera(args, s.report);
			camera = s.report["camera"];
			renderer = s.report["renderer"];
			first = s.frames;
		} else {
			PictureDifference total;
			for (size_t i = 0; i < times.size(); ++i) {
				const PictureDifference d = compare(first[i], s.frames[i]);
				total.changed += d.changed / float(times.size());
				total.blurredRms += d.blurredRms / float(times.size());
			}
			row["changedPercent"] = percent(total.changed);
			row["blurredRms"] = hundredths(total.blurredRms);
		}
		rows.push_back(std::move(row));
		for (size_t i = 0; i < times.size(); ++i)
			cells.push_back(framed(s.frames[i], times.size() == 1 ? v.label : v.label + " " + seconds(times[i])));
	}
	writeSheet(cells, times.size() == 1 ? opt<int>(args, "columns", 0) : int(times.size()), out);
	return { { "variants", std::move(rows) }, { "times", times }, { "camera", camera }, { "renderer", renderer }, { "image", out } };
}

// ---- cost ------------------------------------------------------------------------

/// What a budget can limit, and which of a metric's numbers it goes by: one
/// slow frame may be the machine's doing, one crowded frame never is.
struct Metric {
	const char* name;
	const char* of;	///< null when it is one number
};
constexpr Metric kMetrics[] = { { "gpuMs", "p95" }, { "gpuRelative", "p95" }, { "cpuMs", "p95" }, { "particles", "max" },
	{ "drawCalls", "max" }, { "triangles", "max" }, { "fill", "max" }, { "overdraw", "max" }, { "textureMB", nullptr }, { "modelMB", nullptr } };

json costRun(const json& args, const Context& ctx)
{
	std::string path;
	load(args, &path);
	const json budget = args.value("budget", json());
	if (!budget.is_null()) checkBudget(json::object(), budget);	// refuse a wrong one before the measuring
	std::vector<std::string> argv = { "--cost" };
	for (const char* key : { "from", "duration", "fps" })
		if (args.contains(key) && !args[key].is_null()) argv.insert(argv.end(), { std::string("--") + key, number(opt<double>(args, key, 0.0)) });
	viewArguments(args, argv, 1280, 720);
	const json report = play(ctx, path, std::move(argv));
	json out = report["outputs"][0];
	out.erase("kind");
	out["renderer"] = report["renderer"];
	out["camera"] = report["camera"];
	if (!report.value("problems", json::array()).empty()) out["problems"] = report["problems"];
	const json& laps = out["gpuMsOfLaps"];
	const auto [least, most] = std::minmax_element(laps.begin(), laps.end());
	if (most->get<double>() > least->get<double>() * 1.3 && most->get<double>() - least->get<double>() > 0.1)
		out["note"] = "the GPU times differ between the laps: something else keeps this machine busy, measure again";
	if (!budget.is_null()) {
		out["budget"] = checkBudget(out, budget);
		out["withinBudget"] = std::all_of(out["budget"].begin(), out["budget"].end(), [](const json& row) { return row["ok"].get<bool>(); });
	}
	return out;
}

const char* const kTimesProperty = R"("times": { "type": "array", "items": { "type": "number" }, "description": "Seconds of each frame." })";
const char* const kTimeProperty = R"("time": { "type": "number", "description": "One time, in seconds, instead of times." })";
const char* const kOutProperty = R"("out": { "type": "string", "description": "Where to save the .png (default: a temporary file)." })";

} // namespace

json checkBudget(const json& cost, const json& budget)
{
	if (!budget.is_object() || budget.empty())
		throw ToolError("\"budget\" is { metric: limit, ... }");
	std::string known;
	for (const Metric& m : kMetrics) known += (known.empty() ? "" : ", ") + std::string(m.name);
	for (const auto& [key, limit] : budget.items()) {
		if (std::none_of(std::begin(kMetrics), std::end(kMetrics), [&](const Metric& m) { return key == m.name; }))
			throw ToolError("no metric \"" + key + "\" to budget; there are " + known);
		if (!limit.is_number() || limit.get<double>() < 0.0)
			throw ToolError("the budget for \"" + key + "\" is a number from 0");
	}
	json rows = json::array();
	for (const Metric& m : kMetrics) {
		if (!budget.contains(m.name) || !cost.contains(m.name)) continue;
		const double value = m.of ? cost[m.name][m.of].get<double>() : cost[m.name].get<double>(), limit = budget[m.name].get<double>();
		json row = { { "metric", m.name }, { "limit", limit }, { "value", value }, { "ok", value <= limit } };
		if (m.of) row["of"] = m.of;
		// under the limit without the particles only the GPU knows
		if (cost.contains("fillLeavesOut") && (row["metric"] == "fill" || row["metric"] == "overdraw")) row["leavesOut"] = cost["fillLeavesOut"];
		rows.push_back(std::move(row));
	}
	return rows;
}

void addStudyTools(std::vector<Tool>& list)
{
	list.push_back({ "compare_effects",
		"Two versions side by side: A over B over their difference (4 times as bright), from one camera at the same "
		"times, with numbers. Either side can be a picture instead of an effect: a reference to match, or an "
		"editor_capture. Numbers are out of 255: rms compares pixel by pixel, blurredRms compares light and shape and "
		"forgives sparks that land elsewhere, so lower it when matching a reference. For two effects \"edits\" lists "
		"the properties, tracks, stages and events that differ.",
		schemaOf(object({ R"("path": { "type": "string", "description": "A: an .fxeffect file, or a .png or .jpg picture." })",
			R"("with": { "type": "string", "description": "B: another .fxeffect file or picture. A picture sets the frame's shape." })",
			kTimesProperty, kTimeProperty,
			R"("count": { "type": "integer", "description": "Number of evenly spread frames when no times are given (default 4, at most 16). Effects only." })",
			R"("from": { "type": "number", "description": "Start of the span the count covers (default 0)." })",
			R"("duration": { "type": "number", "description": "Length of that span (default: to A's end)." })",
			kOutProperty }).c_str(),
			{ "path", "with" }, true), false, compareRun });

	list.push_back({ "render_variants",
		"One effect with several changes tried, in one labelled picture, without touching the file: \"vary\" gives one "
		"property several values, \"variants\" gives each variant its own edits. All are drawn from one camera at the "
		"same time (default: the middle of the varied track, or of the effect) or times (a row for each variant). changedPercent and blurredRms compare each "
		"with the first. Apply the one you pick with set_properties or editor_apply.",
		schemaOf(object({ kPathProperty,
			R"("vary": { "type": "object", "properties": {
				"track": { "description": "Index, \"#id\" or name; leave out for effect properties.", "type": ["integer", "string"] },
				"id": { "type": "string", "description": "Property id, e.g. emitter.rate." },
				"values": { "type": "array", "minItems": 1, "items": {} } }, "required": ["id", "values"] })",
			R"("variants": { "type": "array", "minItems": 1, "items": { "type": "object", "properties": {
				"name": { "type": "string", "description": "Its label in the picture." },
				"edits": { "type": "array", "items": { "type": "object", "properties": {
					"track": { "type": ["integer", "string"] }, "id": { "type": "string" }, "value": {} }, "required": ["id", "value"] } } },
				"required": ["edits"] } })",
			R"("base": { "type": "boolean", "description": "Draw the effect as it is first (default true)." })",
			kTimeProperty, kTimesProperty,
			R"("columns": { "type": "integer", "description": "Frames per row, for one time (default: a square-ish grid)." })",
			kOutProperty }).c_str(),
			{ "path" }, true), false, variantsRun });

	list.push_back({ "effect_cost",
		"Plays the effect at a fixed frame rate and says what it takes: GPU and CPU milliseconds a frame, particles, draw "
		"calls, triangles, texture and model memory, fill (the area its sprites cover, 1 = the picture once) and overdraw "
		"(most sprites over each other), each with mean, p95, max and the time of the largest, and the share of each "
		"track. GPU numbers leave out the scene around the effect and hold for this machine only; gpuRelative divides "
		"them by the empty scene's time (sceneGpuMs) and changes least between runs, so compare versions by it. When "
		"the effect glows, glowGpuMs is the part of gpuMs its glow takes. Counts "
		"and fill are the same on every machine. With a budget the answer says what is over it.",
		schemaOf(object({ kPathProperty,
			R"("budget": { "type": "object", "description": "Limits. Times go by the 95th percentile, the rest by the largest.", "additionalProperties": false, "properties": {
				"gpuMs": { "type": "number" }, "gpuRelative": { "type": "number" }, "cpuMs": { "type": "number" },
				"particles": { "type": "number" }, "drawCalls": { "type": "number" }, "triangles": { "type": "number" },
				"fill": { "type": "number" }, "overdraw": { "type": "number" },
				"textureMB": { "type": "number" }, "modelMB": { "type": "number" } } })",
			R"("from": { "type": "number", "description": "Start of the span (default 0)." })",
			R"("duration": { "type": "number", "description": "Length of the span (default: to the end)." })",
			R"("fps": { "type": "integer", "description": "Frames per second it plays at (default 60)." })" }).c_str(),
			{ "path" }, true), true, costRun });
}

} // namespace fx::tool
