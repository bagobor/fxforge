#pragma once

// The 3D picture with WebGL 2, for browsers without WebGPU: the plan
// ScenePlanner makes (scene_plan.h), drawn with the Slang SceneRenderer uses,
// as GLSL (fx_gl_glsl.h, which the build makes with tools/wgsl2glsl). The two
// should give the same picture. GlFluidRenderer does the liquid surfaces; where
// it can't, their particles are sprites. GlGlowRenderer does the glow; where it
// can't, the effect is drawn without.

#include "scene_plan.h"
#include "web_gl.h"

#include <memory>
#include <string>

namespace fx::web {

class GlSceneRenderer {
public:
	GlSceneRenderer();
	~GlSceneRenderer();

	bool init(Gl& gl, std::string& error);

	/// Uploads what the frame needs; before draw(), in the same frame. An
	/// effect that glows is drawn here, into a picture that draw() shows.
	void prepare(const SceneFrame& frame);
	/// Draws into the frame's target (Gl::beginFrame()).
	void draw();

	size_t drawCalls() const { return m_drawCalls; }

	struct Impl;

private:
	std::unique_ptr<Impl> m_impl;
	size_t m_drawCalls = 0;
};

} // namespace fx::web
