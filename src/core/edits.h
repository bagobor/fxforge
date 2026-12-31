#pragma once
// Edits of an effect's structure given as JSON: tracks added, copied and
// moved, stages and events replaced. The file tools (fxtool) and the open
// editor (live_commands) take the same fields and refuse the same mistakes.
//
// Each returns false (or null) with `error` set when it refuses. The effect
// may be half changed by then: edit a copy.

#include "core/effect.h"

#include <nlohmann/json.hpp>

#include <string>

namespace fx::edit {

using json = nlohmann::json;

/// Adds a track from { type, simulation?, name?, start?, end? }. Types are
/// the ones a person can add: baked particles come from bake_track.
Track* addTrack(Effect& effect, const json& from, std::string& error);

/// Copies a track, right after it, under { name? }.
Track* duplicateTrack(Effect& effect, uint32_t id, const json& from, std::string& error);

/// Moves a track to the index `to`, counted without it.
bool moveTrack(Effect& effect, uint32_t id, const json& to, std::string& error);

/// Replaces the stages with [{ name, start, loop?, crossfade? }], put in
/// time order.
bool setStages(Effect& effect, const json& list, std::string& error);

/// Replaces an event track's events with [{ time, name, payload? }], put in
/// time order.
bool setEvents(Track& track, const json& list, std::string& error);

/// Replaces the parameters with [{ name, type?, value? min? max? | color?,
/// links: [{ track | trackId, property, mode?, from?, to? }] }]. A link's
/// track is a name, an index or "#id"; its property must be one the
/// parameter can act on.
bool setParameters(Effect& effect, const json& list, std::string& error);

} // namespace fx::edit
