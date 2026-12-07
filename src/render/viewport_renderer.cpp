#include "render/viewport_renderer.h"

#if FXFORGE_WITH_VSD
#include "render/vsd_viewport_renderer.h"
#endif

#include <algorithm>

namespace fx {

namespace {

/// Renderer3D straight into the window: it clears the rectangle to the
/// background and draws the grid as lines.
class ClassicViewportRenderer final : public ViewportRenderer {
public:
	const char* name() const override { return "classic"; }

	bool init(vk::Context& ctx, std::string& error) override { return m_r3d.init(ctx, error); }
	void shutdown() override { m_r3d.shutdown(); }
	bool reloadShaders(const sfx::Package& package, std::string& error) override { return m_r3d.reloadShaders(package, error); }

	void prepare(const ViewportFrame& frame) override
	{
		m_rect = frame.rect;
		m_background = frame.background;
		Renderer3DFrame f;
		f.list = frame.list;
		f.assets = frame.assets;
		f.camera = frame.camera;
		f.aspect = float(std::max(frame.rect.extent.width, 1u)) / float(std::max(frame.rect.extent.height, 1u));
		f.lines = frame.lines;
		f.grid = frame.grid ? GridLines::Full : GridLines::None;
		m_r3d.prepare(f);
	}

	void record(VkCommandBuffer cmd) override { m_r3d.record(cmd, m_rect, &m_background); }

	size_t drawCalls() const override { return m_r3d.drawCalls(); }

private:
	Renderer3D m_r3d;
	VkRect2D m_rect{};
	glm::vec3 m_background{ 0.f };
};

} // namespace

bool growBounds(const RenderList& list, glm::vec3& mn, glm::vec3& mx)
{
	bool any = false;
	for (const ParticleVisual& p : list.particles) {
		mn = glm::min(mn, p.pos - glm::vec3(p.size));
		mx = glm::max(mx, p.pos + glm::vec3(p.size));
		any = true;
	}
	for (const MeshDraw& d : list.meshes) {
		if (!d.model) continue;
		for (const MeshNodeDraw& n : d.nodes) {
			for (int i = 0; i < 8; ++i) {
				const glm::vec3 c{ (i & 1) ? d.model->boundsMax.x : d.model->boundsMin.x,
					(i & 2) ? d.model->boundsMax.y : d.model->boundsMin.y,
					(i & 4) ? d.model->boundsMax.z : d.model->boundsMin.z };
				const glm::vec3 w = glm::vec3(n.world * glm::vec4(c, 1.f));
				mn = glm::min(mn, w);
				mx = glm::max(mx, w);
			}
			any = true;
		}
	}
	// a decal's picture, flat across the middle of its box
	for (const DecalDraw& d : list.decals) {
		for (int i = 0; i < 4; ++i) {
			const glm::vec3 w = glm::vec3(d.world * glm::vec4((i & 1) ? 0.5f : -0.5f, 0.f, (i & 2) ? 0.5f : -0.5f, 1.f));
			mn = glm::min(mn, w);
			mx = glm::max(mx, w);
		}
		any = true;
	}
	return any;
}

void frameCamera(OrbitCamera& camera, const RenderList& list)
{
	glm::vec3 mn(1e30f), mx(-1e30f);
	if (!growBounds(list, mn, mx)) {
		mn = glm::vec3(-1.f, 0.f, -1.f);
		mx = glm::vec3(1.f, 2.f, 1.f);
	}
	camera.frame(mn, mx);
}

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
