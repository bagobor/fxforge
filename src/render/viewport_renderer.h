#pragma once

// What the editor's 3D viewport draws with. The editor talks to this
// interface only; each backend decides how an effect's render list becomes
// pixels in the viewport's rectangle of the window.
//
//   "vsd"      vsd-render (github.com/bagobor/vsd-render): lit, shadowed,
//              tonemapped HDR. The default when fxforge is built with it.
//   "classic"  fxforge's own forward renderer (Renderer3D), drawn straight
//              into the window.
//
// A frame goes:
//
//   ctx.beginFrame();            // command buffer begun, no render pass
//   r->prepare(frame);           // uploads and offscreen work
//   ctx.beginPass(clear);
//   r->record(ctx.cmd());        // draws into frame.rect
//   ...                          // the GUI
//   ctx.endFrame();

#include "core/player.h"
#include "render/camera.h"
#include "render/renderer3d.h"
#include "render/vk_context.h"

#include <memory>
#include <string>
#include <vector>

namespace fx {

struct ViewportFrame {
	const RenderList* list = nullptr;
	AssetCache* assets = nullptr;
	const OrbitCamera* camera = nullptr;
	const std::vector<LineVertex>* lines = nullptr;	///< gizmos, may be null
	/// Every mesh the effect can draw (EffectPlayer::preloadMeshes), so a
	/// backend can get them ready before they appear. May be null.
	const RenderList* preload = nullptr;
	bool grid = true;					///< the ground grid
	glm::vec3 background{ 0.f };		///< display colour behind the effect
	VkRect2D rect{};					///< framebuffer pixels; empty = nothing to draw
	/// Smooths jagged edges (meshes, lines, particles) in the finished picture:
	/// FXAA in the vsd backend's blit. The classic backend ignores it.
	bool fxaa = false;
};

class ViewportRenderer {
public:
	virtual ~ViewportRenderer() = default;

	virtual const char* name() const = 0;
	virtual bool init(vk::Context& ctx, std::string& error) = 0;
	virtual void shutdown() = 0;

	/// After Context::beginFrame and before Context::beginPass: uploads what
	/// the frame needs and records any work that renders outside the window's
	/// pass.
	virtual void prepare(const ViewportFrame& frame) = 0;
	/// Inside the window's pass: draws the frame prepare() was given into its
	/// rectangle.
	virtual void record(VkCommandBuffer cmd) = 0;

	virtual size_t drawCalls() const = 0;

	/// Hot reload: rebuilds what is drawn with fx.slang from a new cook of it
	/// (see Renderer3D::reloadShaders). False, drawing on with the old
	/// shaders, when it cannot.
	virtual bool reloadShaders(const sfx::Package& package, std::string& error) = 0;
};

/// Grows the box mn..mx to hold everything in a render list; false when the
/// list draws nothing. Start with mn = +big and mx = -big.
bool growBounds(const RenderList& list, glm::vec3& mn, glm::vec3& mx);

/// Points the camera at everything in a render list (or at a default box when
/// it is empty), keeping its angles.
void frameCamera(OrbitCamera& camera, const RenderList& list);

/// The backends this build has, the default first.
std::vector<std::string> viewportRendererNames();

/// A backend by name, or the default for an empty name. Null, with `error`
/// set, for a name this build does not have.
std::unique_ptr<ViewportRenderer> createViewportRenderer(const std::string& name, std::string& error);

} // namespace fx
