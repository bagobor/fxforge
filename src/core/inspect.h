#pragma once

// Effects as data for tools: describing an effect and its properties as
// JSON, changing properties from JSON values, checking an effect for
// problems and running it without a renderer. fxtool's commands and its MCP
// server are built on these; nothing here needs a GPU.
//
// Property values in JSON:
//
//   float, int, uint   a number
//   bool               true / false
//   text               a string
//   enum               one of the property's option names (or its index)
//   vec3               [x, y, z]
//   curves             a constant in the form above ([r, g, b, a] for a
//                      colour), or {"keys": [[time, value, "interp"], ...]}
//                      with interp one of step, linear, smooth (linear when
//                      left out). Keys are sorted by time.

#include "core/effect.h"
#include "core/properties.h"

#include <nlohmann/json.hpp>

#include <string>

namespace fx::inspect {

using json = nlohmann::json;

/// The effect at a glance: its settings, stages and one line per track.
json describeEffect(const Effect& effect);

/// A property with its value: id, label, kind, value and, where they apply,
/// min, max, options, over ("life" for curves over a particle's age).
json describeProperty(const Property& p, bool withValue = true);

/// Every property of a track (or of the effect, for a null track), without
/// the section headings.
json describeProperties(Effect& effect, Track* track, bool withValues = true);

/// A track by index (a number, from 0), by id ("#3") or by name. Null with
/// `error` set when there is none or the name is not unique.
Track* findTrack(Effect& effect, const json& ref, std::string& error);

/// Sets a property from a JSON value (see the top of this file). Values are
/// clamped to the property's range. False with `error` set when the value
/// does not fit the property.
bool setProperty(const Property& p, const json& value, std::string& error);

/// Sets `id` on a track (or on the effect, for a null track).
bool setProperty(Effect& effect, Track* track, const std::string& id, const json& value, std::string& error);

/// What changed from one effect to the other, in properties: {effect:
/// [{id, a, b}], tracks: [{track, changes: [...], events?}], onlyInA,
/// onlyInB, stages?, parameters?}, without the parts that are the same. Tracks pair up by
/// id and name, then by name, then by id, always of one type.
json difference(const Effect& a, const Effect& b);

/// Track types, the properties each has, enum names, builtin textures and
/// the value forms above: what an agent needs before it edits an effect.
json schema();

/// Problems in an effect: files it cannot find, tracks that never play,
/// stages out of order... Each is {severity: "error" | "warning", message,
/// track?}. `effectPath` is where relative file names are looked up.
json validate(const Effect& effect, const std::string& effectPath);

/// Plays the effect once from start to end with no renderer and no sound:
/// particle counts over time, the events fired, and what the player could
/// not load. Looping stages play one lap.
json simulate(const Effect& effect, const std::string& effectPath, int fps = 30);

/// A float as tools print it: without the noise of its binary form.
double tidy(float v);

} // namespace fx::inspect
