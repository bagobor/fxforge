#include "fluid_renderer_gl.h"

#include "fluid_shaders_gl.h"

#include <cstddef>
#include <initializer_list>
#include <iostream>
#include <string>

namespace fx::web {

namespace {

namespace fluid = fx::fluid;

/// The scene has uniform block 0 and texture units 0 and 1.
constexpr GLuint kFrameBinding = 1;
constexpr GLint kFirstUnit = 2;
/// The samplers, in the order of their units.
constexpr const char* kSamplers[] = { "depthMap", "colorSum", "lookSum", "nearest", "tileMap", "backdrop" };
enum Unit { DepthMap, ColorSum, LookSum, Nearest, TileMap, Backdrop, kUnits };

void bindTexture(Unit unit, GLuint tex)
{
	glActiveTexture(GLenum(GL_TEXTURE0 + kFirstUnit + unit));
	glBindTexture(GL_TEXTURE_2D, tex);
}

} // namespace

struct GlFluidRenderer::Impl {
	struct Program {
		GLuint id = 0;
		GLint tint = -1, ball = -1;
		void push(const fluid::Push& p) const
		{
			glUniform4fv(tint, 1, &p.tint.x);
			glUniform4fv(ball, 1, &p.ball.x);
		}
	};
	enum class State : uint8_t { New, Ready, Failed } state = State::New;
	Gl* gl = nullptr;
	Program tiles, thickness, depth, smooth, soften, surface;
	GLuint frame = 0, vaoBalls = 0, vaoRows = 0;

	// every target is a texture; the pairs are blurred from one into the other
	glm::uvec2 size{ 0 };
	fluid::Tiles grid;
	GLuint map[2]{}, color[2]{}, look[2]{}, solid = 0, tileMap = 0;
	GLuint solidFbo = 0, tileFbo = 0, sumFbo = 0, depthFbo = 0, mapFbo[2]{}, softenFbo[2]{};
	// the picture behind the liquid, as big as the frame
	GLuint backdrop = 0, backdropFbo = 0;
	glm::uvec2 backdropSize{ 0 }, frameSize{ 0 }, corner{ 0 };

	~Impl()
	{
		if (!gl) return;	// nothing made, and maybe no context
		for (const Program* p : { &tiles, &thickness, &depth, &smooth, &soften, &surface })
			if (p->id) glDeleteProgram(p->id);
		dropTargets();
		glDeleteTextures(1, &backdrop);
		glDeleteFramebuffers(1, &backdropFbo);
		glDeleteBuffers(1, &frame);
		glDeleteVertexArrays(1, &vaoBalls);
		glDeleteVertexArrays(1, &vaoRows);
	}

	bool build();
	bool program(Program& p, const char* label, std::initializer_list<const char*> vs, std::initializer_list<const char*> fs);
	void dropTargets();
	bool createTargets(glm::uvec2 wanted);
	void takeBackdrop();
};

bool GlFluidRenderer::Impl::program(Program& p, const char* label, std::initializer_list<const char*> vs,
	std::initializer_list<const char*> fs)
{
	std::string v = kGlFluidCommon, f = kGlFluidCommon;
	for (const char* s : vs) v += s;
	for (const char* s : fs) f += s;
	p.id = glProgram(label, v.c_str(), f.c_str());
	if (!p.id) return false;
	const GLuint block = glGetUniformBlockIndex(p.id, "FluidFrame");
	if (block != GL_INVALID_INDEX) glUniformBlockBinding(p.id, block, kFrameBinding);
	glUseProgram(p.id);
	for (GLint i = 0; i < kUnits; ++i) glUniform1i(glGetUniformLocation(p.id, kSamplers[i]), kFirstUnit + i);
	p.tint = glGetUniformLocation(p.id, "pcTint");
	p.ball = glGetUniformLocation(p.id, "pcBall");
	glUseProgram(0);
	return true;
}

bool GlFluidRenderer::Impl::build()
{
	// 16-bit floats to blend and 32-bit ones to write
	if (!gl->extension("EXT_color_buffer_float")) {
		std::cerr << "WebGL: no EXT_color_buffer_float, liquids are drawn as sprites\n";
		return false;
	}
	if (!program(tiles, "fluid tiles", { kGlBallCommon, kGlTileVS }, { kGlTileFS })
		|| !program(thickness, "fluid thickness", { kGlBallCommon, kGlBallVS }, { kGlThicknessFS })
		|| !program(depth, "fluid depth", { kGlBallCommon, kGlBallVS }, { kGlDepthFS })
		|| !program(smooth, "fluid smooth", { kGlScreenVS }, { kGlScreenFragment, kGlSmoothFS })
		|| !program(soften, "fluid soften", { kGlScreenVS }, { kGlScreenFragment, kGlSoftenFS })
		|| !program(surface, "fluid surface", { kGlScreenVS }, { kGlScreenFragment, kGlSurfaceFS }))
		return false;

	glGenBuffers(1, &frame);
	glBindBuffer(GL_UNIFORM_BUFFER, frame);
	glBufferData(GL_UNIFORM_BUFFER, sizeof(FluidUBO), nullptr, GL_DYNAMIC_DRAW);
	glBindBuffer(GL_UNIFORM_BUFFER, 0);
	glGenVertexArrays(1, &vaoRows);	// no attributes: the rows come from gl_VertexID
	glGenVertexArrays(1, &vaoBalls);
	glBindVertexArray(vaoBalls);
	for (GLuint a = 0; a < 4; ++a) {
		glEnableVertexAttribArray(a);
		glVertexAttribDivisor(a, 1);
	}
	glBindVertexArray(0);
	return true;
}

void GlFluidRenderer::Impl::dropTargets()
{
	// 0 is skipped
	const GLuint textures[] = { map[0], map[1], color[0], color[1], look[0], look[1], solid, tileMap };
	const GLuint fbos[] = { solidFbo, tileFbo, sumFbo, depthFbo, mapFbo[0], mapFbo[1], softenFbo[0], softenFbo[1] };
	glDeleteTextures(GLsizei(std::size(textures)), textures);
	glDeleteFramebuffers(GLsizei(std::size(fbos)), fbos);
}

bool GlFluidRenderer::Impl::createTargets(glm::uvec2 wanted)
{
	if (wanted == size) return true;
	dropTargets();
	size = wanted;
	grid = fluid::tilesFor(size.x, size.y);
	glActiveTexture(GL_TEXTURE0 + kFirstUnit);
	auto texture = [](GLuint& t, GLenum format, uint32_t w, uint32_t h) {
		glGenTextures(1, &t);
		glBindTexture(GL_TEXTURE_2D, t);
		glTexStorage2D(GL_TEXTURE_2D, 1, format, GLsizei(w), GLsizei(h));
		// read texel by texel, but without this a texture is not complete
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	};
	for (int i = 0; i < 2; ++i) {
		texture(map[i], GL_RG32F, size.x, size.y);
		texture(color[i], GL_RGBA16F, size.x, size.y);
		texture(look[i], GL_RGBA16F, size.x, size.y);
	}
	texture(solid, GL_DEPTH_COMPONENT24, size.x, size.y);
	texture(tileMap, GL_R8, grid.across, grid.down);
	glActiveTexture(GL_TEXTURE0);

	bool complete = true;
	auto target = [&](GLuint& fbo, std::initializer_list<GLuint> colors, GLuint depthTexture) {
		glGenFramebuffers(1, &fbo);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		GLenum buffers[2] = { GL_NONE, GL_NONE };
		GLsizei n = 0;
		for (GLuint t : colors) {
			buffers[n] = GLenum(GL_COLOR_ATTACHMENT0 + n);
			glFramebufferTexture2D(GL_FRAMEBUFFER, buffers[n++], GL_TEXTURE_2D, t, 0);
		}
		if (depthTexture) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depthTexture, 0);
		glDrawBuffers(std::max(n, 1), buffers);
		complete = complete && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	};
	target(solidFbo, {}, solid);
	target(tileFbo, { tileMap }, 0);
	target(sumFbo, { color[0], look[0] }, solid);
	target(depthFbo, { map[0] }, solid);
	for (int i = 0; i < 2; ++i) {
		target(mapFbo[i], { map[i] }, 0);
		target(softenFbo[i], { color[i], look[i] }, 0);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, gl->target());
	return complete;
}

/// The frame so far, resolved: the scene's part of it.
void GlFluidRenderer::Impl::takeBackdrop()
{
	if (backdropSize != frameSize) {
		backdropSize = frameSize;
		if (!backdropFbo) glGenFramebuffers(1, &backdropFbo);
		glDeleteTextures(1, &backdrop);
		glGenTextures(1, &backdrop);
		bindTexture(Backdrop, backdrop);
		glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, GLsizei(frameSize.x), GLsizei(frameSize.y));
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glBindFramebuffer(GL_FRAMEBUFFER, backdropFbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, backdrop, 0);
	}
	glBindFramebuffer(GL_READ_FRAMEBUFFER, gl->target());
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, backdropFbo);
	const GLint x = GLint(corner.x), y = GLint(corner.y), r = x + GLint(size.x), t = y + GLint(size.y);
	glBlitFramebuffer(x, y, r, t, x, y, r, t, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_FRAMEBUFFER, gl->target());
}

GlFluidRenderer::GlFluidRenderer() : m_impl(std::make_unique<Impl>()) {}
GlFluidRenderer::~GlFluidRenderer() = default;

bool GlFluidRenderer::ready(Gl& gl, glm::uvec2 size)
{
	Impl& r = *m_impl;
	if (r.state == Impl::State::New) {
		r.gl = &gl;
		r.state = r.build() ? Impl::State::Ready : Impl::State::Failed;
	}
	if (r.state == Impl::State::Ready && !r.createTargets(size)) {
		std::cerr << "WebGL: no targets for liquids, they are drawn as sprites\n";
		r.state = Impl::State::Failed;
	}
	return r.state == Impl::State::Ready;
}

void GlFluidRenderer::measure(const ScenePlan& plan, glm::uvec2 corner, glm::uvec2 frame, GLuint instances,
	const std::function<void()>& solids)
{
	Impl& r = *m_impl;
	r.corner = corner;
	r.frameSize = frame;
	const FluidUBO ubo = plan.fluidUniforms(r.size, corner, frame, true);
	glBindBuffer(GL_UNIFORM_BUFFER, r.frame);
	glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ubo), &ubo);
	glBindBufferBase(GL_UNIFORM_BUFFER, kFrameBinding, r.frame);

	constexpr GLfloat kNothing[4] = {}, kFar = 1.f;
	auto clear = [&](GLint targets) {
		for (GLint i = 0; i < targets; ++i) glClearBufferfv(GL_COLOR, i, kNothing);
	};
	auto drawBalls = [&](const Impl::Program& p) {
		glUseProgram(p.id);
		glBindVertexArray(r.vaoBalls);
		glBindBuffer(GL_ARRAY_BUFFER, instances);
		for (const SurfaceBalls& b : plan.surface) {
			p.push(fluid::ballPush(b.tint, b.stretch, b.emissive));
			constexpr size_t offsets[4] = { offsetof(ParticleInstance, posSize), offsetof(ParticleInstance, color),
				offsetof(ParticleInstance, velRot), offsetof(ParticleInstance, extra) };
			for (GLuint a = 0; a < 4; ++a)
				glVertexAttribPointer(a, 4, GL_FLOAT, GL_FALSE, sizeof(ParticleInstance),
					reinterpret_cast<const void*>(b.first * sizeof(ParticleInstance) + offsets[a]));
			glDrawArraysInstanced(GL_TRIANGLES, 0, 6, GLsizei(b.count));
		}
	};

	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_BLEND);
	glDisable(GL_DEPTH_TEST);
	glBindFramebuffer(GL_FRAMEBUFFER, r.tileFbo);
	glViewport(0, 0, GLsizei(r.grid.across), GLsizei(r.grid.down));
	clear(1);
	drawBalls(r.tiles);

	glViewport(0, 0, GLsizei(r.size.x), GLsizei(r.size.y));
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDepthMask(GL_TRUE);
	glBindFramebuffer(GL_FRAMEBUFFER, r.solidFbo);
	glClearBufferfv(GL_DEPTH, 0, &kFar);
	solids();
	glBindFramebuffer(GL_FRAMEBUFFER, r.sumFbo);
	clear(2);
	glDepthMask(GL_FALSE);
	glEnable(GL_BLEND);
	glBlendEquation(GL_FUNC_ADD);
	glBlendFunc(GL_ONE, GL_ONE);
	drawBalls(r.thickness);
	glDisable(GL_BLEND);
	glDepthMask(GL_TRUE);
	glBindFramebuffer(GL_FRAMEBUFFER, r.depthFbo);
	clear(1);
	drawBalls(r.depth);
	glDisable(GL_DEPTH_TEST);

	// The rows leave the rest of a target as it is, and it has to be empty:
	// the second of a pair is cleared when it is first drawn to.
	glBindVertexArray(r.vaoRows);
	bindTexture(TileMap, r.tileMap);
	const GLsizei corners = GLsizei(6 * r.grid.down);
	glUseProgram(r.smooth.id);
	const auto smooth = fluid::smoothPushes(fluid::blurWidth(plan.surface));
	for (size_t i = 0; i < smooth.size(); ++i) {
		glBindFramebuffer(GL_FRAMEBUFFER, r.mapFbo[1 - i % 2]);
		if (i == 0) clear(1);
		bindTexture(DepthMap, r.map[i % 2]);
		r.smooth.push(smooth[i]);
		glDrawArrays(GL_TRIANGLES, 0, corners);
	}
	glUseProgram(r.soften.id);
	bindTexture(DepthMap, r.map[0]);
	bindTexture(Nearest, r.solid);
	const auto soften = fluid::softenPushes();
	for (size_t i = 0; i < soften.size(); ++i) {
		glBindFramebuffer(GL_FRAMEBUFFER, r.softenFbo[1 - i % 2]);
		if (i == 0) clear(2);
		bindTexture(ColorSum, r.color[i % 2]);
		bindTexture(LookSum, r.look[i % 2]);
		r.soften.push(soften[i]);
		glDrawArrays(GL_TRIANGLES, 0, corners);
	}

	glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glActiveTexture(GL_TEXTURE0);
	glBindFramebuffer(GL_FRAMEBUFFER, r.gl->target());
	glViewport(0, 0, GLsizei(frame.x), GLsizei(frame.y));
}

void GlFluidRenderer::draw()
{
	Impl& r = *m_impl;
	r.takeBackdrop();
	glUseProgram(r.surface.id);
	glBindBufferBase(GL_UNIFORM_BUFFER, kFrameBinding, r.frame);
	bindTexture(DepthMap, r.map[0]);
	bindTexture(ColorSum, r.color[0]);
	bindTexture(LookSum, r.look[0]);
	bindTexture(TileMap, r.tileMap);
	bindTexture(Backdrop, r.backdrop);
	glActiveTexture(GL_TEXTURE0);
	glBindVertexArray(r.vaoRows);
	glDrawArrays(GL_TRIANGLES, 0, GLsizei(6 * r.grid.down));
	glBindVertexArray(0);
}

} // namespace fx::web
