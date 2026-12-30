#pragma once
// What the tools share: reading arguments, opening and saving effects, and
// drawing them through fxplay.

#include "core/inspect.h"
#include "tool/tools.h"

#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace fx::tool {

// ---- arguments ---------------------------------------------------------------

std::string text(const json& args, const char* key);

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

/// A number a float can hold.
float finite(const json& from, const char* key, float fallback);
std::string lowerExtension(const std::string& path);
void requireEffectName(const std::string& path);
Effect load(const json& args, std::string* pathOut = nullptr);
/// Writes the effect to "save_as", or back to where it came from.
std::string save(const Effect& effect, const json& args);
Track* trackOf(Effect& effect, const json& args, const char* key = "track");
/// The track an edit names, or null for the effect itself (no track, null,
/// or "effect").
Track* optionalTrack(Effect& effect, const json& args);
/// Sets [{ track?, id, value }] on the effect, in order. Returns the track
/// (0 for the effect) and property of each.
std::vector<std::pair<uint32_t, std::string>> setAll(Effect& effect, const json& edits);
std::string slug(const std::string& s);
json problemsOf(const Effect& effect, const std::string& path);

// ---- drawing, through fxplay ---------------------------------------------------

/// A new file name in a folder only this process uses.
std::string tempFile(const std::string& effectPath, const char* kind, const char* extension = ".png");
/// "out", or a new temporary picture.
std::string pictureOut(const json& args, const std::string& effectPath, const char* kind);
/// A number as fxplay reads it back to the same float.
std::string number(double v);
/// The size, camera, grid and renderer options. `width` and `height` are
/// used when the arguments give none.
void viewArguments(const json& args, std::vector<std::string>& argv, int width, int height);
/// Runs fxplay headless on an effect and returns what it reports.
json play(const Context& ctx, const std::string& effectPath, std::vector<std::string> extra);
/// The parts of fxplay's report a caller wants next to its picture.
json reportSummary(const json& report);

// ---- schemas -------------------------------------------------------------------

json schemaOf(const char* own, std::vector<std::string> required, bool view = false);
std::string object(std::initializer_list<const char*> members);

inline constexpr const char* kPathProperty = R"("path": { "type": "string", "description": "The .fxeffect file." })";
inline constexpr const char* kSaveAsProperty =
	R"("save_as": { "type": "string", "description": "Write the result to this .fxeffect instead of changing the file in place." })";
inline constexpr const char* kTrackProperty =
	R"("track": { "description": "A track: its index (from 0), \"#id\" or its name.", "type": ["integer", "string"] })";

} // namespace fx::tool
