#pragma once

// gamegui's render device over WebGL 2, for browsers without WebGPU: the
// same vertices, shaders (GuiDevice's WGSL in GLSL ES 3.00) and blending as
// GuiDevice, drawn into the frame's target (web::Gl) as gamegui asks.

#include "web_gl.h"

#include <guilib/guilib.h>
#include <guiplatform/common/quad_vertices.h>

#include <memory>

namespace fx::web {

class GlGuiDevice : public gui::RenderDevice {
public:
	GlGuiDevice(gui::filesystem_ptr fs, Gl& gl);
	~GlGuiDevice() override;

	/// Draws go into the frame's target until endFrame().
	void beginFrame();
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
