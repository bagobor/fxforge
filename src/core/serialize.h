#pragma once

// Effects as JSON (.fxeffect). Fields a file leaves out keep their defaults,
// so older files load after new fields are added.

#include "core/effect.h"

#include <nlohmann/json_fwd.hpp>

#include <string>

namespace fx {

inline constexpr int kEffectFormatVersion = 1;

nlohmann::json toJson(const Effect& effect);
bool fromJson(const nlohmann::json& j, Effect& effect, std::string& error);

nlohmann::json toJson(const EmitterParams& emitter);
void fromJson(const nlohmann::json& j, EmitterParams& emitter);

std::string saveEffectString(const Effect& effect);
bool loadEffectString(const std::string& text, Effect& effect, std::string& error);

bool saveEffect(const std::string& path, const Effect& effect, std::string& error);
bool loadEffect(const std::string& path, Effect& effect, std::string& error);

} // namespace fx
