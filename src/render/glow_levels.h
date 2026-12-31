#pragma once

// The numbers behind the glow that its renderers share: GlowView (Vulkan), and
// web/src's GlowRenderer (WebGPU) and GlGlowRenderer (WebGL 2). The shaders
// come from shaders/glow.slang and read this push block.

#include "core/effect.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace fx::glow {

/// glow.slang's GlowPush.
struct Push {
	glm::vec4 area{ 0.f }, params{ 0.f };
};

constexpr int kMaxLevels = 8;

struct Levels {
	struct Level {
		uint32_t width = 1, height = 1;
		float coarser = 0.f;	///< the share of the coarser ones in what this one ends up as
	};
	std::array<Level, kMaxLevels> level;	///< from half the picture's size on
	int count = 0;
};

/// The levels for a picture. How far they reach goes by its height, so a glow
/// takes the same part of the picture at any size.
inline Levels levelsFor(uint32_t width, uint32_t height, float radius)
{
	Levels out;
	out.count = std::clamp(int(std::log2(float(std::max(std::min(width, height), 1u)))) - 2, 1, kMaxLevels);
	const float offset = std::log2(720.f / float(std::max(height, 1u)));
	const float middle = 5.f * std::clamp(radius, 0.f, 1.f);
	constexpr float kSpread = 1.6f;	// levels
	float sum = 0.f;	// of this level's weight and the coarser ones'
	for (int i = out.count - 1; i >= 0; --i) {
		const float d = (float(i) + offset - middle) / kSpread;
		const float weight = std::max(std::exp(-0.5f * d * d), 1e-6f);
		out.level[i] = { std::max(width >> (i + 1), 1u), std::max(height >> (i + 1), 1u), sum / (sum + weight) };
		sum += weight;
	}
	return out;
}

inline glm::vec4 areaOf(const Levels::Level& l) { return { 0.f, 0.f, float(l.width), float(l.height) }; }

inline Push brightPush(const Levels& l, const Glow& g)
{
	return { areaOf(l.level[0]), { g.threshold, g.threshold * 0.5f, 0.f, 0.f } };
}
inline Push downPush(const Levels& l, int to) { return { areaOf(l.level[to]), glm::vec4(0.f) }; }
inline Push upPush(const Levels& l, int to) { return { areaOf(l.level[to]), { l.level[to].coarser, 0.f, 0.f, 0.f } }; }
inline Push compositePush(glm::vec4 area, const Glow& g) { return { area, { g.strength, 0.f, 0.f, 0.f } }; }

} // namespace fx::glow
