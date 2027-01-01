#include "web_gl.h"

#include "page.h"

#include <emscripten/html5.h>

#include <algorithm>
#include <iostream>
#include <vector>

namespace fx::web {

namespace {

Gl gGl;

GLuint compile(const char* label, GLenum type, const char* source)
{
	const GLuint s = glCreateShader(type);
	glShaderSource(s, 1, &source, nullptr);
	glCompileShader(s);
	GLint ok = 0;
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		GLint length = 0;
		glGetShaderiv(s, GL_INFO_LOG_LENGTH, &length);
		std::vector<char> log(size_t(std::max(length, 1)));
		glGetShaderInfoLog(s, GLsizei(log.size()), nullptr, log.data());
		std::cerr << "WebGL: " << label << (type == GL_VERTEX_SHADER ? " vertex" : " fragment")
				  << " shader did not compile:\n" << log.data() << "\n";
		glDeleteShader(s);
		return 0;
	}
	return s;
}

} // namespace

Gl& gl() { return gGl; }

GLuint glProgram(const char* label, const char* vs, const char* fs)
{
	const GLuint v = compile(label, GL_VERTEX_SHADER, vs);
	const GLuint f = compile(label, GL_FRAGMENT_SHADER, fs);
	if (!v || !f) return 0;
	const GLuint p = glCreateProgram();
	glAttachShader(p, v);
	glAttachShader(p, f);
	glLinkProgram(p);
	glDeleteShader(v);
	glDeleteShader(f);
	GLint ok = 0;
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		GLint length = 0;
		glGetProgramiv(p, GL_INFO_LOG_LENGTH, &length);
		std::vector<char> log(size_t(std::max(length, 1)));
		glGetProgramInfoLog(p, GLsizei(log.size()), nullptr, log.data());
		std::cerr << "WebGL: " << label << " program did not link:\n" << log.data() << "\n";
		glDeleteProgram(p);
		return 0;
	}
	return p;
}

GLuint glProgram(const char* label, const GlStage& vs, const GlStage& fs, std::span<const GlBinding> bindings)
{
	const GLuint p = glProgram(label, vs.code, fs.code);
	if (!p) return 0;
	bool known = true;
	auto at = [&](const GlName& n) {
		for (const GlBinding& b : bindings)
			if (b.slang == n.slang) return b.at;
		std::cerr << "WebGL: nothing is bound to " << n.slang << " of the " << label << " shader\n";
		known = false;
		return GLuint(0);
	};
	glUseProgram(p);
	for (const GlStage* stage : { &vs, &fs }) {
		for (const GlName& n : stage->blocks) {
			const GLuint block = glGetUniformBlockIndex(p, n.glsl);
			if (block != GL_INVALID_INDEX) glUniformBlockBinding(p, block, at(n));
		}
		for (const GlName& n : stage->textures) glUniform1i(glGetUniformLocation(p, n.glsl), GLint(at(n)));
	}
	glUseProgram(0);
	if (known) return p;
	glDeleteProgram(p);
	return 0;
}

bool Gl::init(std::string& error)
{
	EmscriptenWebGLContextAttributes attrs;
	emscripten_webgl_init_context_attributes(&attrs);
	attrs.majorVersion = 2;
	attrs.minorVersion = 0;
	// The frame draws into its own multisampled target, and endFrame() makes
	// its alpha 1 before the resolve: an RGBA canvas has the same format, so
	// the resolve needs no conversion.
	attrs.alpha = true;
	attrs.premultipliedAlpha = true;
	attrs.depth = false;
	attrs.stencil = false;
	attrs.antialias = false;
	attrs.powerPreference = EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE;
	attrs.enableExtensionsByDefault = false;
	const EMSCRIPTEN_WEBGL_CONTEXT_HANDLE context = emscripten_webgl_create_context("#canvas", &attrs);
	if (context <= 0) {
		error = "no WebGL 2 context on #canvas";
		return false;
	}
	if (emscripten_webgl_make_context_current(context) != EMSCRIPTEN_RESULT_SUCCESS) {
		error = "could not use the WebGL 2 context";
		return false;
	}
	m_context = context;
	emscripten_set_webglcontextlost_callback("#canvas", nullptr, false, [](int, const void*, void*) {
		std::cerr << "WebGL context lost\n";
		graphicsLost();
		return false;
	});
	GLint maxSamples = 0;
	glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
	m_samples = std::clamp(int(maxSamples), 1, 4);
	glGenFramebuffers(1, &m_fbo);
	glGenRenderbuffers(1, &m_color);
	glGenRenderbuffers(1, &m_depth);
	return true;
}

bool Gl::extension(const char* name) const
{
	return m_context && emscripten_webgl_enable_extension(m_context, name);
}

void Gl::setTarget(GLuint fbo)
{
	m_target = fbo;
	glBindFramebuffer(GL_FRAMEBUFFER, target());
}

void Gl::resize(uint32_t width, uint32_t height)
{
	m_width = width;
	m_height = height;
	glBindRenderbuffer(GL_RENDERBUFFER, m_color);
	glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_samples, GL_RGBA8, GLsizei(width), GLsizei(height));
	glBindRenderbuffer(GL_RENDERBUFFER, m_depth);
	glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_samples, GL_DEPTH_COMPONENT24, GLsizei(width), GLsizei(height));
	glBindRenderbuffer(GL_RENDERBUFFER, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_color);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_depth);
	const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE) std::cerr << "WebGL: frame target incomplete (" << status << ")\n";
}

bool Gl::beginFrame(uint32_t width, uint32_t height, glm::vec3 clear)
{
	if (!m_context || width == 0 || height == 0) return false;
	if (emscripten_is_webgl_context_lost(m_context)) return false;
	if (width != m_width || height != m_height) resize(width, height);
	glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
	glViewport(0, 0, GLsizei(width), GLsizei(height));
	glDisable(GL_SCISSOR_TEST);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDepthMask(GL_TRUE);
	glClearColor(clear.r, clear.g, clear.b, 1.f);
	glClearDepthf(1.f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	return true;
}

void Gl::endFrame()
{
	if (!m_context || !m_width || !m_height) return;
	// blending leaves alpha below 1 here and there: the canvas is opaque
	glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
	glDisable(GL_SCISSOR_TEST);
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
	glClearColor(0.f, 0.f, 0.f, 1.f);
	glClear(GL_COLOR_BUFFER_BIT);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

	glBindFramebuffer(GL_READ_FRAMEBUFFER, m_fbo);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
	const GLint w = GLint(m_width), h = GLint(m_height);
	glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	// glGetError() waits for the GPU process: only the first frames ask
	if (++m_checkedFrames <= 120)
		for (GLenum e = glGetError(); e != GL_NO_ERROR && m_errorsLogged < 8; e = glGetError(), ++m_errorsLogged)
			std::cerr << "WebGL error 0x" << std::hex << e << std::dec << "\n";
}

} // namespace fx::web
