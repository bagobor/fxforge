#pragma once

// gamegui's render device over WebGPU, for the browser build: the same
// vertices, shaders (ported from gamegui's Vulkan GLSL to WGSL) and blending
// as gamegui's Vulkan device, drawn into the frame's pass (web::Gpu).

#include "web_gpu.h"

#include <guilib/guilib.h>
#include <guiplatform/common/quad_vertices.h>

#include <memory>
#include <vector>

namespace fx::web {

class GuiDevice : public gui::RenderDevice {
public:
	GuiDevice(gui::filesystem_ptr fs, Gpu& gpu);
	~GuiDevice() override;

	/// Draws go into gpu.pass() until endFrame().
	void beginFrame();
	/// Uploads the frame's vertices; before Gpu::endFrame() submits.
	void endFrame();

	gui::TexturePtr createTexture(const void* data, size_t size, unsigned int width, unsigned int height,
		gui::Texture::PixelFormat format) override;
	gui::TexturePtr createTexture(const std::string& filename) override;

	void renderImmediate(const gui::QuadInfo& q, gui::Texture* texture, bool isAdditive) override;
	void render(const gui::Batches& batches, const gui::Quads& quads, size_t numBatches, gui::Size scale) override;

	struct Impl;

private:
	gui::filesystem_ptr m_fs;
	std::unique_ptr<Impl> m_impl;
};

} // namespace fx::web
