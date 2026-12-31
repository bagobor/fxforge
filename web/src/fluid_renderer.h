#pragma once

// The liquid surface with WebGPU: what fxforge's FluidSurface does with
// Vulkan, with the same numbers (render/fluid_screen.h) and its
// shaders (fluid.slang, cooked to WGSL). GlFluidRenderer is its WebGL 2 twin.
//
// measure() draws the balls into targets of its own and smooths them, before
// the frame's pass; draw() shades the liquid in that pass.

#include "scene_plan.h"
#include "web_gpu.h"

#include <functional>
#include <memory>

namespace fx::web {

class FluidRenderer {
public:
	/// The targets of the pass measure() calls `solids` in, for their
	/// pipeline: not to be written.
	static constexpr wgpu::TextureFormat kSumFormat = wgpu::TextureFormat::RGBA16Float;
	static constexpr uint32_t kSumTargets = 2;

	FluidRenderer();
	~FluidRenderer();

	/// Queues the work for the plan's surface, on its own, ahead of the
	/// frame's. `corner` and `size`: the scene's pixels in a target of
	/// `frame` pixels. `solids` draws the depth of what can hide the liquid.
	void measure(Gpu& gpu, const ScenePlan& plan, glm::uvec2 corner, glm::uvec2 size, glm::uvec2 frame,
		const wgpu::Buffer& instances, const std::function<void(const wgpu::RenderPassEncoder&)>& solids);
	/// The liquid measure() found, over what the target's backdrop() shows,
	/// in its pass. The viewport is the scene's.
	void draw(PassTarget& target);

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace fx::web
