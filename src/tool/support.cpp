#include "tool/support.h"

#include "core/process.h"
#include "core/serialize.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace fx::tool {

// ---- arguments -------------------------------------------------------------

std::string text(const json& args, const char* key)
{
	if (!args.contains(key) || !args[key].is_string() || args[key].get<std::string>().empty())
		throw ToolError(std::string("\"") + key + "\" is needed (a string)");
	return args[key].get<std::string>();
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

Effect load(const json& args, std::string* pathOut)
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

Track* trackOf(Effect& effect, const json& args, const char* key)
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

std::vector<std::pair<uint32_t, std::string>> setAll(Effect& effect, const json& edits)
{
	if (!edits.is_array() || edits.empty())
		throw ToolError("\"edits\" is needed: a list of { track?, id, value }");
	std::vector<std::pair<uint32_t, std::string>> touched;
	size_t n = 0;
	for (const json& edit : edits) {
		const std::string where = "edit " + std::to_string(++n) + ": ";
		if (!edit.is_object() || !edit.contains("id") || !edit["id"].is_string() || !edit.contains("value"))
			throw ToolError(where + "an edit is { track?, id, value }");
		Track* t = nullptr;
		try {
			t = optionalTrack(effect, edit);
		} catch (const ToolError& err) {
			throw ToolError(where + err.what());
		}
		std::string error;
		if (!inspect::setProperty(effect, t, edit["id"].get<std::string>(), edit["value"], error))
			throw ToolError(where + error);
		touched.push_back({ t ? t->id : 0, edit["id"].get<std::string>() });
	}
	return touched;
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

std::string tempFile(const std::string& effectPath, const char* kind, const char* extension)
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
		+ std::to_string(counter++) + extension)).string();
}

std::string pictureOut(const json& args, const std::string& effectPath, const char* kind)
{
	const std::string out = opt<std::string>(args, "out", "");
	if (out.empty())
		return tempFile(effectPath, kind);
	if (lowerExtension(out) != ".png")
		throw ToolError("\"out\" ends in .png");
	return out;
}

std::string number(double v)
{
	char buf[48];
	std::snprintf(buf, sizeof(buf), "%.9g", v);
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
	if (args.contains("parameters") && !args["parameters"].is_null()) {
		if (!args["parameters"].is_object()) throw ToolError("\"parameters\" is {name: number or [r, g, b]}");
		for (const auto& [name, value] : args["parameters"].items()) {
			std::string text;
			if (value.is_number()) text = number(value.get<double>());
			else if (value.is_string()) text = value.get<std::string>();
			else if (value.is_array())
				for (const json& c : value) {
					if (!c.is_number()) throw ToolError("the parameter \"" + name + "\" takes a number or [r, g, b]");
					text += (text.empty() ? "" : ",") + number(c.get<double>());
				}
			argv.insert(argv.end(), { "--set", name + "=" + text });
		}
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

namespace {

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
	"parameters": { "type": "object", "description": "Values for the effect's parameters, as a game would set them: {name: number, [r, g, b] or \"#rrggbb\"}." },
	"zoom": { "type": "number", "description": "Closer than the automatic framing when above 1, further when below." },
	"grid": { "type": "boolean", "description": "Show the ground grid (default true)." },
	"renderer": { "type": "string", "enum": ["vsd", "classic"], "description": "vsd (default): lit, shadowed. classic: plain forward renderer." }
})");

} // namespace

json schemaOf(const char* own, std::vector<std::string> required, bool view)
{
	json properties = json::parse(own);
	if (view)
		properties.update(kViewSchema);
	return { { "type", "object" }, { "properties", properties }, { "required", required } };
}

std::string object(std::initializer_list<const char*> members)
{
	std::string out = "{";
	for (const char* m : members) out += (out.size() > 1 ? ", " : "") + std::string(m);
	return out + "}";
}

} // namespace fx::tool
