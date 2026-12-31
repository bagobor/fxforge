#include "glow_renderer_gl.h"

#include "glow_gl_glsl.h"

#include <render/glow_levels.h>

#include <algorithm>
#include <array>
#include <iostream>

namespace fx::web {

namespace {

namespace glow = fx::glow;

// Where glow.slang's block and textures are bound: past the scene's and the
// liquid's blocks, and on units that both bind again.
enum : GLuint { kPushBinding = 4 };
enum Unit : GLuint { Image = 2, GlowUnit = 3 };
constexpr GlBinding kBindings[] = {
	{ "pc", kPushBinding },
	{ "image", Image },
	{ "glow", GlowUnit },
};

void bindTexture(Unit unit, GLuint tex)
{
	glActiveTexture(GL_TEXTURE0 + unit);
	glBindTexture(GL_TEXTURE_2D, tex);
	glActiveTexture(GL_TEXTURE0);
}

} // namespace

struct GlGlowRenderer::Impl {
	enum class State : uint8_t { New, Ready, Failed } state = State::New;
	Gl* gl = nullptr;
	GLuint bright = 0, down = 0, up = 0, composite = 0;	// programs
	GLuint pushes = 0, vao = 0;
	GLint samples = 0;

	glm::uvec2 size{ 0 };
	int levels = 0;
	GLuint color = 0, depth = 0, fbo = 0;	///< the scene, multisampled
	GLuint scene = 0, sceneFbo = 0;			///< and resolved
	std::array<GLuint, glow::kMaxLevels> level{}, levelFbo{};

	~Impl()
	{
		if (!gl) return;	// nothing made, and maybe no context
		for (GLuint p : { bright, down, up, composite })
			if (p) glDeleteProgram(p);
		dropTargets();
		glDeleteBuffers(1, &pushes);
		glDeleteVertexArrays(1, &vao);
	}

	bool build();
	void dropTargets();
	bool createTargets(glm::uvec2 wanted);
	/// One step, over the whole viewport.
	void draw(GLuint program, GLuint image, const glow::Push& p) const;
};

bool GlGlowRenderer::Impl::build()
{
	if (!gl->extension("EXT_color_buffer_float")) {
		std::cerr << "WebGL: no EXT_color_buffer_float, effects are drawn without their glow\n";
		return false;
	}
	auto program = [](GLuint& p, const char* label, const GlStage& fs) {
		p = glProgram(label, glsl::glowVS, fs, kBindings);
		return p != 0;
	};
	if (!program(bright, "glow bright", glsl::brightFS) || !program(down, "glow down", glsl::downFS)
		|| !program(up, "glow up", glsl::upFS) || !program(composite, "glow composite", glsl::compositeFS))
		return false;
	// a GPU may multisample floats less than bytes
	GLint most = 0;
	glGetInternalformativ(GL_RENDERBUFFER, GL_RGBA16F, GL_SAMPLES, 1, &most);
	samples = std::min(most, GLint(gl->samples()));

	glGenBuffers(1, &pushes);
	glBindBuffer(GL_UNIFORM_BUFFER, pushes);
	glBufferData(GL_UNIFORM_BUFFER, sizeof(glow::Push), nullptr, GL_STREAM_DRAW);
	glBindBuffer(GL_UNIFORM_BUFFER, 0);
	glGenVertexArrays(1, &vao);	// no attributes: the corners come from gl_VertexID
	return true;
}

void GlGlowRenderer::Impl::dropTargets()
{
	// 0 is skipped
	glDeleteRenderbuffers(1, &color);
	glDeleteRenderbuffers(1, &depth);
	glDeleteTextures(1, &scene);
	glDeleteTextures(GLsizei(level.size()), level.data());
	glDeleteFramebuffers(1, &fbo);
	glDeleteFramebuffers(1, &sceneFbo);
	glDeleteFramebuffers(GLsizei(levelFbo.size()), levelFbo.data());
	level = levelFbo = {};
}

bool GlGlowRenderer::Impl::createTargets(glm::uvec2 wanted)
{
	if (wanted == size) return true;
	dropTargets();
	size = wanted;
	bool complete = true;
	auto check = [&] { complete = complete && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE; };
	auto buffer = [&](GLuint& b, GLenum format) {
		glGenRenderbuffers(1, &b);
		glBindRenderbuffer(GL_RENDERBUFFER, b);
		glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, format, GLsizei(size.x), GLsizei(size.y));
	};
	buffer(color, GL_RGBA16F);
	buffer(depth, GL_DEPTH_COMPONENT24);
	glBindRenderbuffer(GL_RENDERBUFFER, 0);
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
	check();

	auto target = [&](GLuint& t, GLuint& f, uint32_t w, uint32_t h) {
		glGenTextures(1, &t);
		bindTexture(Image, t);
		glActiveTexture(GL_TEXTURE0 + Image);
		glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, GLsizei(w), GLsizei(h));
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glActiveTexture(GL_TEXTURE0);
		glGenFramebuffers(1, &f);
		glBindFramebuffer(GL_FRAMEBUFFER, f);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
		check();
	};
	const glow::Levels l = glow::levelsFor(size.x, size.y, 0.f);	// the sizes are the same for any radius
	levels = l.count;
	target(scene, sceneFbo, size.x, size.y);
	for (int i = 0; i < levels; ++i)
		target(level[size_t(i)], levelFbo[size_t(i)], l.level[size_t(i)].width, l.level[size_t(i)].height);
	glBindFramebuffer(GL_FRAMEBUFFER, gl->target());
	return complete;
}

void GlGlowRenderer::Impl::draw(GLuint program, GLuint image, const glow::Push& p) const
{
	glUseProgram(program);
	glBindBuffer(GL_UNIFORM_BUFFER, pushes);
	glBufferData(GL_UNIFORM_BUFFER, sizeof(p), &p, GL_STREAM_DRAW);
	glBindBuffer(GL_UNIFORM_BUFFER, 0);
	glBindBufferBase(GL_UNIFORM_BUFFER, kPushBinding, pushes);
	bindTexture(Image, image);
	glBindVertexArray(vao);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glBindVertexArray(0);
}

GlGlowRenderer::GlGlowRenderer() : m_impl(std::make_unique<Impl>()) {}
GlGlowRenderer::~GlGlowRenderer() = default;

bool GlGlowRenderer::ready(Gl& gl, glm::uvec2 size)
{
	Impl& r = *m_impl;
	if (r.state == Impl::State::New) {
		r.gl = &gl;
		r.state = r.build() ? Impl::State::Ready : Impl::State::Failed;
	}
	if (r.state == Impl::State::Ready && !r.createTargets(size)) {
		std::cerr << "WebGL: no targets of floats, effects are drawn without their glow\n";
		r.state = Impl::State::Failed;
	}
	return r.state == Impl::State::Ready;
}

void GlGlowRenderer::begin(glm::vec3 clear)
{
	Impl& r = *m_impl;
	r.gl->setTarget(r.fbo);
	glViewport(0, 0, GLsizei(r.size.x), GLsizei(r.size.y));
	glDisable(GL_SCISSOR_TEST);
	glDepthMask(GL_TRUE);
	glClearColor(clear.r, clear.g, clear.b, 1.f);
	glClearDepthf(1.f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

void GlGlowRenderer::spread(const fx::Glow& glow)
{
	Impl& r = *m_impl;
	const GLint w = GLint(r.size.x), h = GLint(r.size.y);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, r.fbo);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r.sceneFbo);
	glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);

	const glow::Levels levels = glow::levelsFor(r.size.x, r.size.y, glow.radius);
	auto into = [&](int i) {
		const glow::Levels::Level& l = levels.level[size_t(i)];
		glBindFramebuffer(GL_FRAMEBUFFER, r.levelFbo[size_t(i)]);
		glViewport(0, 0, GLsizei(l.width), GLsizei(l.height));
	};
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_BLEND);
	into(0);
	r.draw(r.bright, r.scene, glow::brightPush(levels, glow));
	for (int i = 1; i < r.levels; ++i) {
		into(i);
		r.draw(r.down, r.level[size_t(i - 1)], glow::downPush(levels, i));
	}
	glEnable(GL_BLEND);
	glBlendEquation(GL_FUNC_ADD);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	for (int i = r.levels - 2; i >= 0; --i) {
		into(i);
		r.draw(r.up, r.level[size_t(i + 1)], glow::upPush(levels, i));
	}
	r.gl->setTarget(0);
	glViewport(0, 0, GLsizei(r.gl->width()), GLsizei(r.gl->height()));
}

void GlGlowRenderer::draw(const fx::Glow& glow, glm::ivec2 corner)
{
	Impl& r = *m_impl;
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_BLEND);
	bindTexture(GlowUnit, r.level[0]);
	r.draw(r.composite, r.scene, glow::compositePush({ corner, r.size }, glow));
}

} // namespace fx::web
