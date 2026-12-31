#pragma once

// The browser build's GPU: a WebGPU device, the page's canvas, and one render
// pass a frame that the 3D scene draws in. The pass renders at 4x MSAA (the
// browser build's antialiasing) and resolves into the canvas. A scene with a
// glow has a pass of its own, into a picture of floats (GlowRenderer).
//
// The canvas is 8-bit UNORM, written with display values as they are: the
// native build's window works the same way (see SceneRenderer for the lit
// meshes, which encode their own sRGB).
//
// An adapter and a device only come asynchronously, so main() calls
// requestWebGpu() first and starts the player from its callback.

#include <sfx/wgpu.h>
#include <webgpu/webgpu_cpp.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace fx::web {

/// Multisampled colour and depth that a pass draws in, and resolves into a
/// picture. A scene with liquid in it stops the pass once, for a picture of
/// what lies behind.
class PassTarget {
public:
	static constexpr uint32_t kSamples = 4;
	static constexpr wgpu::TextureFormat kDepthFormat = wgpu::TextureFormat::Depth24Plus;

	void resize(const wgpu::Device& device, wgpu::TextureFormat format, glm::uvec2 size);
	/// The next pass() starts one with `encoder`, cleared, whose picture ends up in `resolve`.
	void begin(const wgpu::CommandEncoder& encoder, const wgpu::TextureView& resolve, glm::vec3 clear);
	/// The pass. The first call after begin() opens it.
	const wgpu::RenderPassEncoder& pass();
	/// Between begin() and the first pass(): takeBackdrop() will be called.
	void keepBackdrop();
	/// Copies what the pass has drawn so far to backdrop(). The pass goes on
	/// as a new one: pipelines, bindings, viewport and scissor start over.
	void takeBackdrop();
	/// As big as the target. Another view after resize().
	const wgpu::TextureView& backdrop() const { return m_backdropView; }
	/// Ends the pass; opens it before, if nothing drew, for the clear.
	void end();

	glm::uvec2 size() const { return m_size; }
	wgpu::TextureFormat format() const { return m_format; }

private:
	void open(bool first);

	wgpu::Device m_device;
	wgpu::TextureFormat m_format = wgpu::TextureFormat::Undefined;
	glm::uvec2 m_size{ 0 };
	wgpu::TextureView m_color, m_depth;	///< multisampled
	wgpu::TextureView m_backdropView;	///< made by the first frame that needs it
	wgpu::CommandEncoder m_encoder;
	wgpu::TextureView m_resolve;
	glm::vec3 m_clear{ 0.f };
	bool m_split = false;	///< there is a backdrop still to take
	wgpu::RenderPassEncoder m_pass;
};

class Gpu {
public:

	/// The surface on the page's #canvas. After requestWebGpu() succeeded.
	bool init(std::string& error);

	/// Starts a frame `width` x `height` device pixels big: the canvas's
	/// texture and an encoder. False when the canvas has nothing to draw in
	/// this frame.
	bool beginFrame(uint32_t width, uint32_t height, glm::vec3 clear);
	/// Ends the pass and submits. Writes queued with queue() before this land
	/// before the pass runs.
	void endFrame();

	const wgpu::Device& device() const { return m_device; }
	const wgpu::Queue& queue() const { return m_queue; }
	wgpu::TextureFormat format() const { return m_format; }
	/// What the frame's pass draws in.
	PassTarget& frame() { return m_frame; }
	/// The frame's pass. The first call of a frame opens it, cleared.
	const wgpu::RenderPassEncoder& pass() { return m_frame.pass(); }
	uint32_t width() const { return m_width; }
	uint32_t height() const { return m_height; }

	// set by requestWebGpu
	wgpu::Instance m_instance;
	wgpu::Adapter m_adapter;
	wgpu::Device m_device;
	wgpu::Queue m_queue;

private:
	void configure(uint32_t width, uint32_t height);

	wgpu::Surface m_surface;
	wgpu::TextureFormat m_format = wgpu::TextureFormat::BGRA8Unorm;
	uint32_t m_width = 0, m_height = 0;
	PassTarget m_frame;
	wgpu::CommandEncoder m_encoder;
};

/// The one GPU of the page.
Gpu& gpu();

/// Asks the browser for an adapter and a device; calls `done` once, with an
/// empty string or with why there is no WebGPU. The page's ?renderer=webgl
/// skips WebGPU, so the WebGL 2 fallback can be tried anywhere.
void requestWebGpu(std::function<void(const std::string& error)> done);

/// A shader module from WGSL source; logs compile errors to the console.
wgpu::ShaderModule shaderModule(const wgpu::Device& device, const char* label, const char* wgsl);

/// What a shader's `name` is bound to, for sfx::wgpu::Effect::bindGroup().
inline sfx::wgpu::Resource resource(std::string_view name, const wgpu::Buffer& buffer)
{
	sfx::wgpu::Resource r;
	r.name = name;
	r.buffer = buffer;
	return r;
}
inline sfx::wgpu::Resource resource(std::string_view name, const wgpu::TextureView& view)
{
	sfx::wgpu::Resource r;
	r.name = name;
	r.view = view;
	return r;
}
inline sfx::wgpu::Resource resource(std::string_view name, const wgpu::Sampler& sampler)
{
	sfx::wgpu::Resource r;
	r.name = name;
	r.sampler = sampler;
	return r;
}

} // namespace fx::web
