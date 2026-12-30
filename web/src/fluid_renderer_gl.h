#pragma once

// The liquid surface with WebGL 2: FluidRenderer's passes, with GL's rows from
// the bottom (fluid.slang with FX_GL). It needs targets of floats, which WebGL 2 has as an extension:
// ready() says whether they are there.

#include "scene_plan.h"
#include "web_gl.h"

#include <functional>
#include <memory>

namespace fx::web {

class GlFluidRenderer {
public:
	GlFluidRenderer();
	~GlFluidRenderer();

	/// Makes what a scene of this size needs. False when this browser can't
	/// draw liquid; it is asked once, and says so on the console.
	bool ready(Gl& gl, glm::uvec2 size);

	/// Draws the balls of the plan's surface into targets of its own and
	/// smooths them. `corner`: where the scene is in a frame of `frame`
	/// pixels, from the bottom left. `solids` draws the depth of what can hide
	/// the liquid. Leaves the frame's target bound, with the viewport whole.
	void measure(const ScenePlan& plan, glm::uvec2 corner, glm::uvec2 frame, GLuint instances, const std::function<void()>& solids);
	/// The liquid measure() found, over what the frame's target holds. The
	/// caller sets the scene's viewport, the blending and the depth state.
	void draw();

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace fx::web
