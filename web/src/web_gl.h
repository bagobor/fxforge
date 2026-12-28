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
#include <string>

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
	/// The frame's multisampled target. Who binds another one binds this back.
	GLuint target() const { return m_fbo; }
	/// Turns a WebGL extension on; false when the browser hasn't got it.
	bool extension(const char* name) const;

private:
	void resize(uint32_t width, uint32_t height);

	uintptr_t m_context = 0;
	int m_samples = 4;
	uint32_t m_width = 0, m_height = 0;
	GLuint m_fbo = 0, m_color = 0, m_depth = 0;
	int m_checkedFrames = 0, m_errorsLogged = 0;
};

/// The one WebGL 2 context of the page.
Gl& gl();

/// A program from GLSL ES 3.00 sources; logs compile and link errors to the
/// console and returns 0 on failure.
GLuint glProgram(const char* label, const char* vs, const char* fs);

} // namespace fx::web
