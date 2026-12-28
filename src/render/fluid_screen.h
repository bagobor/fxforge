#pragma once

// The numbers behind the liquid surface that its renderers share: FluidSurface
// (Vulkan), and web/src's FluidRenderer (WebGPU) and GlFluidRenderer (WebGL 2).
// The shaders are ports of shaders/fluid.slang and read these two blocks.

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>

namespace fx::fluid {

/// fluid.slang's FluidFrame.
struct Frame {
	glm::mat4 view;
	glm::vec4 proj, size, light, sky, tiles;
};
/// fluid.slang's FluidPush.
struct Push {
	glm::vec4 tint, ball;
};

/// A ball's radius over its sprite's size. The sprite is cut to a soft dot
/// that looks about this large.
constexpr float kBallRadius = 0.38f;
/// How far the depth is blurred, in ball radii, at no and at full smoothing.
constexpr float kBlurLeast = 0.15f, kBlurMost = 2.6f;
/// The blurs, wide to narrow: the narrow ones clean up what the wide ones'
/// two separate directions leave.
constexpr float kBlurs[] = { 1.f, 0.7f, 0.35f };
/// How far the sums are blurred, in ball radii.
constexpr float kSoften = 0.65f;
/// Tiles along the longer side of the picture. A rectangle for each row of
/// them is drawn and not one for each tile: thousands of corners in every
/// pass cost what the empty pixels had.
constexpr uint32_t kTiles = 64;

struct Tiles {
	uint32_t across = 0, down = 0;
	uint32_t size = 0;	///< pixels along a side
};

inline Tiles tilesFor(uint32_t width, uint32_t height)
{
	// even: the pixels whose values a shader compares come in twos
	const uint32_t size = std::max(((std::max(width, height) + kTiles - 1) / kTiles + 1) & ~1u, 8u);
	return { (width + size - 1) / size, (height + size - 1) / size, size };
}

inline Frame frameFor(const glm::mat4& view, const glm::mat4& proj, const glm::vec3& lightDir, const glm::vec3& background,
	bool backdrop, uint32_t width, uint32_t height)
{
	const Tiles tiles = tilesFor(width, height);
	const glm::vec2 size(static_cast<float>(width), static_cast<float>(height));
	Frame f;
	f.view = view;
	f.proj = glm::vec4(proj[0][0], proj[1][1], proj[2][2], proj[3][2]);
	f.size = glm::vec4(size, 1.f / size);
	f.light = glm::vec4(glm::normalize(lightDir), 0.f);
	f.sky = glm::vec4(background, backdrop ? 1.f : 0.f);
	f.tiles = glm::vec4(float(tiles.across), float(tiles.down), float(tiles.size), 0.f);
	return f;
}

inline Push ballPush(const glm::vec4& tint, float stretch, float emissive)
{
	return { tint, glm::vec4(kBallRadius, stretch, emissive, 0.f) };
}

/// One body, one blur: the tracks' own, by how many balls they have. `Balls`
/// has a `smoothing` and a `count`.
template <class Balls>
float blurWidth(const Balls& all)
{
	float smoothing = 0.f, count = 0.f;
	for (const auto& b : all) {
		smoothing += std::clamp(b.smoothing, 0.f, 1.f) * float(b.count);
		count += float(b.count);
	}
	return glm::mix(kBlurLeast, kBlurMost, count > 0.f ? smoothing / count : 0.f);
}

/// The draws of a blur come in pairs, across and then down: an even one reads
/// the first of its two targets and an odd one the second, so that the last
/// ends where the first started.
inline Push blurPush(size_t draw, float scale, float cracks = 0.f)
{
	const bool down = draw % 2 != 0;
	return { glm::vec4(down ? 0.f : 1.f, down ? 1.f : 0.f, scale, down ? 1.f : 0.f), glm::vec4(cracks, 0.f, 0.f, 0.f) };
}

/// The draws of smooth: the blurs, and a pair that closes the cracks.
constexpr size_t kSmoothDraws = 2 * std::size(kBlurs) + 2;

inline std::array<Push, kSmoothDraws> smoothPushes(float width)
{
	std::array<Push, kSmoothDraws> out;
	for (size_t i = 0; i < out.size(); ++i)
		out[i] = i / 2 < std::size(kBlurs) ? blurPush(i, width * kBlurs[i / 2]) : blurPush(i, 0.f, 1.f);
	return out;
}

inline std::array<Push, 2> softenPushes() { return { blurPush(0, kSoften), blurPush(1, kSoften) }; }

} // namespace fx::fluid
