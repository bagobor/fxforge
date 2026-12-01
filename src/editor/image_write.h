#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fx {

/// Writes RGBA8 rows (top first) as a PNG.
bool writePng(const std::string& path, const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height);

} // namespace fx
