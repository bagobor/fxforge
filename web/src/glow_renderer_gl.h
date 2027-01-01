#pragma once

// The glow of an effect (Effect::glow) on WebGL 2: what GlowRenderer does on
// WebGPU, with the same shaders turned into GLSL.

#include "web_gl.h"

#include <core/effect.h>

#include <memory>

namespace fx::web {

class GlGlowRenderer {
public:
	GlGlowRenderer();
	~GlGlowRenderer();

	/// Makes what a scene of this size needs. False when this browser can't
	/// draw into floats, which the console says once: draw without a glow then.
	bool ready(Gl& gl, glm::uvec2 size);
	/// Makes a cleared picture of floats the Gl's target, for the scene.
	void begin(glm::vec3 clear);
	/// Spreads what is bright in it, and makes the frame's target the Gl's again.
	void spread(const fx::Glow& glow);
	/// The scene and its glow, in the bound target. `corner`: that of the
	/// viewport, from the bottom left.
	void draw(const fx::Glow& glow, glm::ivec2 corner);

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace fx::web
