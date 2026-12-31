#include "render/viewport_renderer.h"

#include "render/glow_view.h"

#if FXFORGE_WITH_VSD
#include "render/vsd_viewport_renderer.h"
#endif

#include <algorithm>
#include <iostream>

namespace fx {

namespace {

/// Renderer3D straight into the window: it clears the rectangle to the
/// background and draws the grid as lines. A glowing effect takes a detour
/// through GlowView.
class ClassicViewportRenderer final : public ViewportRenderer {
public:
	const char* name() const override { return "classic"; }

	bool init(vk::Context& ctx, std::string& error) override
	{
		m_ctx = &ctx;
		return m_r3d.init(ctx, error);
	}
	void shutdown() override
	{
		m_r3d.shutdown();
		m_glow.shutdown();
	}
	bool reloadShaders(const sfx::Package& package, std::string& error) override { return m_r3d.reloadShaders(package, error); }

	void prepare(const ViewportFrame& frame) override
	{
		m_rect = frame.rect;
		m_background = frame.background;
		m_glowing = m_glow.start(*m_ctx, frame.glow, frame.rect.extent);
		Renderer3DTarget target;
		target.renderPass = m_ctx->renderPass();
		std::string error;
		if (m_glowing) target = m_glow.target();
		if (target != m_r3d.target() && !m_r3d.setTarget(target, error)) std::cerr << "fxforge: " << error << "\n";

		Renderer3DFrame f;
		f.list = frame.list;
		f.assets = frame.assets;
		f.camera = frame.camera;
		f.aspect = float(std::max(frame.rect.extent.width, 1u)) / float(std::max(frame.rect.extent.height, 1u));
		f.lines = frame.lines;
		f.extent = frame.rect.extent;
		f.background = frame.background;
		f.grid = frame.grid ? GridLines::Full : GridLines::None;
		f.hdr = m_glowing;
		m_r3d.prepare(f);
		if (m_glowing) m_glow.draw(m_ctx->cmd(), m_r3d, VK_NULL_HANDLE, m_background);
	}

	void record(VkCommandBuffer cmd) override
	{
		if (m_glowing) m_glow.composite(cmd, m_ctx->renderPass(), m_rect);
		else m_r3d.record(cmd, m_rect, &m_background);
	}

	size_t drawCalls() const override { return m_r3d.drawCalls(); }
	bool solvesParticles() const override { return m_r3d.solvesParticles(); }

private:
	vk::Context* m_ctx = nullptr;
	Renderer3D m_r3d;
	GlowView m_glow;
	bool m_glowing = false;	///< this frame
	VkRect2D m_rect{};
	glm::vec3 m_background{ 0.f };
};

} // namespace

std::vector<std::string> viewportRendererNames()
{
#if FXFORGE_WITH_VSD
	return { "vsd", "classic" };
#else
	return { "classic" };
#endif
}

std::unique_ptr<ViewportRenderer> createViewportRenderer(const std::string& name, std::string& error)
{
	const std::string n = name.empty() ? viewportRendererNames().front() : name;
	if (n == "classic")
		return std::make_unique<ClassicViewportRenderer>();
#if FXFORGE_WITH_VSD
	if (n == "vsd")
		return makeVsdViewportRenderer();
#endif
	error = "no renderer called \"" + n + "\" in this build (have:";
	for (const std::string& have : viewportRendererNames())
		error += " " + have;
	error += ")";
	return nullptr;
}

} // namespace fx
