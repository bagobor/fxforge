#pragma once

// The browser build's fallback GPU: a WebGL 2 context on the page's canvas,
// for browsers that offer no WebGPU (or no adapter for it). It does the job
// web::Gpu does for WebGPU: one target a frame for the 3D scene, at
// 4x MSAA (or the most the browser allows), resolved into
// the canvas at endFrame().
//
// The canvas is 8-bit and gets display values as they are, as with WebGPU.

#include <GLES3/gl3.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace fx::web {

class Gl {
public:
	/// Makes the WebGL 2 context on #canvas current.
	bool init(std::string& error);

	/// Starts a frame `width` x `height` device pixels big: binds the
	/// multisampled target and clears it to `clear`. False when there is
	/// nothing to draw in.
	bool beginFrame(uint32_t width, uint32_t height, glm::vec3 clear);
	/// Resolves the frame into the canvas.
	void endFrame();

	uint32_t width() const { return m_width; }
	uint32_t height() const { return m_height; }
	int samples() const { return m_samples; }
	/// The multisampled target the scene is drawn in: the frame's, or the one
	/// setTarget() names. Who binds another one binds this back.
	GLuint target() const { return m_target ? m_target : m_fbo; }
	/// Draws the scene into a target of 16-bit floats (GlGlowRenderer's) from
	/// here on, or with 0 into the frame's again, and binds it.
	void setTarget(GLuint fbo);
	bool floatTarget() const { return m_target != 0; }
	/// Turns a WebGL extension on; false when the browser hasn't got it.
	bool extension(const char* name) const;

private:
	void resize(uint32_t width, uint32_t height);

	uintptr_t m_context = 0;
	int m_samples = 4;
	uint32_t m_width = 0, m_height = 0;
	GLuint m_fbo = 0, m_color = 0, m_depth = 0;
	GLuint m_target = 0;	///< in place of m_fbo
	int m_checkedFrames = 0, m_errorsLogged = 0;
};

/// The one WebGL 2 context of the page.
Gl& gl();

/// A program from GLSL ES 3.00 sources; logs compile and link errors to the
/// console and returns 0 on failure.
GLuint glProgram(const char* label, const char* vs, const char* fs);

/// A shader stage cooked from Slang: tools/wgsl2glsl writes these, into
/// fx_gl_glsl.h, fluid_gl_glsl.h and glow_gl_glsl.h, with the names the GLSL
/// has for what the Slang source declares.
struct GlName {
	const char* slang;
	const char* glsl;
};
struct GlAttribute {
	std::string_view name;
	GLuint location;
};
struct GlStage {
	std::span<const GlName> blocks, textures;
	std::span<const GlAttribute> attributes;
	const char* code;

	/// Where a vertex shader reads the input `name`. Does not compile when it
	/// has none.
	consteval GLuint attribute(std::string_view name) const
	{
		for (const GlAttribute& a : attributes)
			if (a.name == name) return a.location;
		throw "the shader has no such attribute";
	}
};
/// A uniform block's binding or a texture's unit, by its name in Slang.
struct GlBinding {
	std::string_view slang;
	GLuint at;
};

/// A program of two cooked stages, with its blocks and textures at `bindings`;
/// logs what fails, a name that is not in `bindings` too, and returns 0.
GLuint glProgram(const char* label, const GlStage& vs, const GlStage& fs, std::span<const GlBinding> bindings);

} // namespace fx::web
