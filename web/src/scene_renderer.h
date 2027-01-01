#pragma once

// The 3D picture of the browser build: fxforge's render list drawn with
// WebGPU, as the native build's vsd backend draws it.
//
// The native vsd backend splits a frame in two. vsd-render draws the solid,
// lit meshes (HDR, a key light, ambient, fog, Reinhard tonemap, sRGB), and
// fxforge's Renderer3D draws everything else on top in display values. This
// renderer keeps that split in one pass: the meshes vsd would take go through
// a "body" shader that does vsd's lighting, tonemap and encode itself (no
// shadows), and the rest goes through Renderer3D's own fx.slang
// (blend modes, skinning, sprites, mesh particles, lines). FluidRenderer does
// the liquid surfaces, GlowRenderer the glow. ScenePlanner decides what to
// draw; GlSceneRenderer draws the same plan with WebGL 2.
//
// The shaders are fx_web.slang, which includes fx.slang, cooked to WGSL.

#include "scene_plan.h"
#include "web_gpu.h"

#include <memory>
#include <string>

namespace fx::web {

class SceneRenderer {
public:
	SceneRenderer();
	~SceneRenderer();

	bool init(Gpu& gpu, std::string& error);

	/// Uploads what the frame needs; before record(), in the same frame. An
	/// effect that glows is drawn here, into a picture that record() shows.
	void prepare(const SceneFrame& frame);
	/// Draws into the frame's pass (Gpu::pass()).
	void record();

	size_t drawCalls() const { return m_drawCalls; }

	struct Impl;

private:
	std::unique_ptr<Impl> m_impl;
	size_t m_drawCalls = 0;
};

} // namespace fx::web
