#pragma once

// The glow of an effect (Effect::glow) on WebGPU, as render/glow_view.h draws
// it on Vulkan and with the same shaders, glow.slang cooked to WGSL. The scene
// goes into a picture of floats; its bright parts are spread over ever smaller
// copies, and draw() puts both on the canvas.

#include "web_gpu.h"

#include <core/effect.h>

#include <memory>

namespace fx::web {

class GlowRenderer {
public:
	static constexpr wgpu::TextureFormat kFormat = wgpu::TextureFormat::RGBA16Float;

	GlowRenderer();
	~GlowRenderer();

	/// Makes what a scene of this size needs. False when the shaders fail,
	/// which the console says once: draw without a glow then.
	bool ready(Gpu& gpu, glm::uvec2 size);
	/// Where the scene goes: a texture of kFormat to resolve into.
	const wgpu::TextureView& scene() const;
	/// Spreads what is bright in scene(). `corner`: where in the frame draw()
	/// will put it.
	void spread(const wgpu::CommandEncoder& encoder, const fx::Glow& glow, glm::uvec2 corner);
	/// The scene and its glow, in the frame's pass. The viewport is the scene's.
	void draw(const wgpu::RenderPassEncoder& pass);

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace fx::web
