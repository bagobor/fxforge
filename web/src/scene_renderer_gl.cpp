#include "scene_renderer_gl.h"

#include "fluid_renderer_gl.h"
#include "scene_shaders_gl.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <string>

namespace fx::web {

namespace {

using fx::BlendMode;

/// Joint matrices a row of the joints texture (four RGBA32F texels each).
constexpr int kJointsPerRow = 256;

const void* offset(size_t bytes)
{
	return reinterpret_cast<const void*>(bytes);
}

/// Points the bound vertex array's first attributes at a model's vertices.
void meshAttribs(GLuint buffer, int32_t baseVertex, bool skin)
{
	const GLsizei stride = sizeof(fx::ModelVertex);
	const size_t base = size_t(std::max(baseVertex, 0)) * stride;
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(fx::ModelVertex, pos)));
	glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(fx::ModelVertex, normal)));
	glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(fx::ModelVertex, uv)));
	if (skin) {
		glVertexAttribIPointer(3, 4, GL_UNSIGNED_SHORT, stride, offset(base + offsetof(fx::ModelVertex, joints)));
		glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(fx::ModelVertex, weights)));
	}
}

/// Colour blending for -1 (opaque) or a BlendMode, as SceneRenderer's
/// blendState() and Renderer3D's blendTarget().
void applyBlend(int blend)
{
	if (blend < 0 || BlendMode(blend) == BlendMode::Cutout) {
		glDisable(GL_BLEND);
		return;
	}
	glEnable(GL_BLEND);
	GLenum eqColor = GL_FUNC_ADD, eqAlpha = GL_FUNC_ADD;
	GLenum srcColor = GL_ONE, dstColor = GL_ZERO, srcAlpha = GL_ONE, dstAlpha = GL_ONE_MINUS_SRC_ALPHA;
	switch (BlendMode(blend)) {
	case BlendMode::Alpha:
		srcColor = GL_SRC_ALPHA;
		dstColor = GL_ONE_MINUS_SRC_ALPHA;
		break;
	case BlendMode::Additive:
		srcColor = GL_SRC_ALPHA;
		dstColor = GL_ONE;
		dstAlpha = GL_ONE;
		break;
	case BlendMode::Premultiplied:
		srcColor = GL_ONE;
		dstColor = GL_ONE_MINUS_SRC_ALPHA;
		break;
	case BlendMode::Multiply:
		srcColor = GL_DST_COLOR;
		dstColor = GL_ZERO;
		srcAlpha = GL_ZERO;
		dstAlpha = GL_ONE;
		break;
	case BlendMode::Screen:
		srcColor = GL_ONE;
		dstColor = GL_ONE_MINUS_SRC_COLOR;
		break;
	case BlendMode::Subtract:
		eqColor = GL_FUNC_REVERSE_SUBTRACT;
		srcColor = GL_SRC_ALPHA;
		dstColor = GL_ONE;
		srcAlpha = GL_ZERO;
		dstAlpha = GL_ONE;
		break;
	case BlendMode::Cutout: break;
	}
	glBlendEquationSeparate(eqColor, eqAlpha);
	glBlendFuncSeparate(srcColor, dstColor, srcAlpha, dstAlpha);
}

} // namespace

struct GlSceneRenderer::Impl {
	// the editor's viewport: a rect of the frame, cleared to the background
	bool inRect = false;
	glm::ivec2 corner{ 0 }, size{ 0 };	///< the scene's part of the frame, from the bottom left
	glm::uvec2 passSize{ 0 };
	glm::vec3 background{ 0.f };
	struct Texture {
		GLuint tex = 0;
		~Texture()
		{
			if (tex) glDeleteTextures(1, &tex);
		}
	};
	struct Model {
		std::weak_ptr<const fx::Model> source;
		GLuint vertices = 0, indices = 0;
		std::vector<std::unique_ptr<Texture>> images;
		~Model()
		{
			const GLuint b[2] = { vertices, indices };
			glDeleteBuffers(2, b);
		}
	};
	struct Program {
		GLuint id = 0;
		GLint pc = -1, pcInfo = -1, decal = -1;
	};
	/// A plan draw with this context's buffers and texture.
	struct Draw {
		const SceneDraw* s;
		const Model* model;	///< null for sprites
		GLuint texture;
		std::array<GLuint, 3> maps;	///< decals: relief, surface and glow
	};

	Gl* gl = nullptr;
	Program line, mesh, body, decal, sprites, meshParticles;
	Program solid;	///< a mesh's depth, for GlFluidRenderer; built with the first liquid
	GLuint vaoLine = 0, vaoMesh = 0, vaoSprites = 0, vaoMeshParticles = 0;
	GLuint camera = 0, instances = 0, lines = 0, joints = 0;
	int jointRows = 0;
	std::vector<glm::mat4> jointData;
	std::unique_ptr<Texture> white;

	std::map<std::string, std::unique_ptr<Texture>> particleTextures;
	std::map<const fx::Model*, std::unique_ptr<Model>> models;
	uint64_t assetGeneration = 0;
	ScenePlanner planner;
	GlFluidRenderer fluid;

	// this frame
	ScenePlan plan;
	std::vector<Draw> draws;
	uint32_t lineCount = 0;
	size_t lineDrawIndex = 0;	///< lines go in before draws[lineDrawIndex]
	size_t surfaceDrawIndex = 0;	///< and the liquid before draws[surfaceDrawIndex]

	~Impl()
	{
		particleTextures.clear();
		models.clear();
		white.reset();
		// without a context (WebGL 2 missing) there is nothing to delete, and
		// a GL call would throw from this destructor
		if (vaoLine) {
			const GLuint vaos[4] = { vaoLine, vaoMesh, vaoSprites, vaoMeshParticles };
			glDeleteVertexArrays(4, vaos);
		}
		if (camera) {
			const GLuint buffers[3] = { camera, instances, lines };
			glDeleteBuffers(3, buffers);
		}
		if (joints) glDeleteTextures(1, &joints);
		for (Program* p : { &line, &mesh, &body, &decal, &sprites, &meshParticles, &solid })
			if (p->id) glDeleteProgram(p->id);
	}

	bool build(std::string& error);
	bool program(Program& p, const char* label, const char* vs, const char* fs, std::string& error);
	std::unique_ptr<Texture> texture(const fx::ModelImage& img, bool srgb);
	GLuint particleTexture(const std::string& name, fx::AssetCache& assets);
	Model* model(const std::shared_ptr<const fx::Model>& m);
	void uploadJoints(const std::vector<glm::mat4>& all);
	const Program& programFor(const SceneDraw& d) const;
	bool liquidReady();
	void bindShared() const;
	void setPush(const Program& p, const SceneDraw& s) const;
	void drawMesh(const Draw& d) const;
	void measureLiquid();
};

bool GlSceneRenderer::Impl::program(Program& p, const char* label, const char* vs, const char* fs, std::string& error)
{
	const std::string v = std::string(kGlSceneCommon) + kGlSceneVertex + vs;
	const std::string f = std::string(kGlSceneCommon) + kGlSceneFragment + fs;
	p.id = glProgram(label, v.c_str(), f.c_str());
	if (!p.id) {
		error = std::string("the WebGL ") + label + " shader did not build";
		return false;
	}
	const GLuint block = glGetUniformBlockIndex(p.id, "Camera");
	if (block != GL_INVALID_INDEX) glUniformBlockBinding(p.id, block, 0);
	glUseProgram(p.id);
	glUniform1i(glGetUniformLocation(p.id, "baseTex"), 0);
	glUniform1i(glGetUniformLocation(p.id, "jointTex"), 1);
	glUniform1i(glGetUniformLocation(p.id, "reliefTex"), 2);
	glUniform1i(glGetUniformLocation(p.id, "surfaceTex"), 3);
	glUniform1i(glGetUniformLocation(p.id, "glowTex"), 4);
	p.pc = glGetUniformLocation(p.id, "pc");
	p.decal = glGetUniformLocation(p.id, "decal");
	p.pcInfo = glGetUniformLocation(p.id, "pcInfo");
	return true;
}

bool GlSceneRenderer::Impl::build(std::string& error)
{
	if (!program(line, "lines", kGlLineVS, kGlLineFS, error) || !program(mesh, "mesh", kGlMeshVS, kGlMeshFS, error)
		|| !program(body, "body", kGlMeshVS, kGlBodyFS, error)
		|| !program(decal, "decal", kGlDecalVS, kGlDecalFS, error)
		|| !program(sprites, "sprites", kGlParticleVS, kGlParticleFS, error)
		|| !program(meshParticles, "mesh particles", kGlParticleMeshVS, kGlParticleMeshFS, error))
		return false;
	glUseProgram(0);

	glGenBuffers(1, &camera);
	glBindBuffer(GL_UNIFORM_BUFFER, camera);
	glBufferData(GL_UNIFORM_BUFFER, sizeof(CameraUBO), nullptr, GL_DYNAMIC_DRAW);
	glBindBuffer(GL_UNIFORM_BUFFER, 0);
	glGenBuffers(1, &instances);
	glGenBuffers(1, &lines);

	// vertex arrays: which attributes each kind of draw reads, and which
	// advance per instance; the pointers are set per draw
	glGenVertexArrays(1, &vaoLine);
	glGenVertexArrays(1, &vaoMesh);
	glGenVertexArrays(1, &vaoSprites);
	glGenVertexArrays(1, &vaoMeshParticles);
	glBindVertexArray(vaoLine);
	for (GLuint a = 0; a < 2; ++a) glEnableVertexAttribArray(a);
	glBindVertexArray(vaoMesh);
	for (GLuint a = 0; a < 5; ++a) glEnableVertexAttribArray(a);
	glBindVertexArray(vaoSprites);
	for (GLuint a = 0; a < 4; ++a) {
		glEnableVertexAttribArray(a);
		glVertexAttribDivisor(a, 1);
	}
	glBindVertexArray(vaoMeshParticles);
	for (GLuint a = 0; a < 7; ++a) {
		glEnableVertexAttribArray(a);
		glVertexAttribDivisor(a, a >= 3 ? 1 : 0);
	}
	glBindVertexArray(0);

	glGenTextures(1, &joints);
	uploadJoints({});

	fx::ModelImage px;
	px.width = px.height = 1;
	px.rgba = { 255, 255, 255, 255 };
	white = texture(px, false);
	return true;
}

std::unique_ptr<GlSceneRenderer::Impl::Texture> GlSceneRenderer::Impl::texture(const fx::ModelImage& img, bool srgb)
{
	if (img.width <= 0 || img.height <= 0 || img.rgba.size() < size_t(img.width) * size_t(img.height) * 4) return nullptr;
	auto t = std::make_unique<Texture>();
	glGenTextures(1, &t->tex);
	glBindTexture(GL_TEXTURE_2D, t->tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexImage2D(GL_TEXTURE_2D, 0, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, img.width, img.height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
		img.rgba.data());
	// no mipmaps, as the WebGPU textures: plain linear filtering
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	return t;
}

GLuint GlSceneRenderer::Impl::particleTexture(const std::string& name, fx::AssetCache& assets)
{
	auto it = particleTextures.find(name);
	if (it == particleTextures.end()) {
		std::shared_ptr<const fx::ModelImage> img = assets.texture(name);
		it = particleTextures.emplace(name, img ? texture(*img, false) : nullptr).first;
	}
	return it->second ? it->second->tex : white->tex;
}

GlSceneRenderer::Impl::Model* GlSceneRenderer::Impl::model(const std::shared_ptr<const fx::Model>& m)
{
	auto it = models.find(m.get());
	if (it != models.end() && !it->second->source.expired()) return it->second.get();
	if (!drawable(m.get())) return nullptr;
	auto g = std::make_unique<Model>();
	g->source = m;
	glGenBuffers(1, &g->vertices);
	glGenBuffers(1, &g->indices);
	glBindBuffer(GL_ARRAY_BUFFER, g->vertices);
	glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(m->vertices.size() * sizeof(fx::ModelVertex)), m->vertices.data(), GL_STATIC_DRAW);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	// the element binding belongs to the bound vertex array: none here
	glBindVertexArray(0);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->indices);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(m->indices.size() * sizeof(uint32_t)), m->indices.data(), GL_STATIC_DRAW);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	for (const fx::ModelImage& img : m->images) g->images.push_back(texture(img, true));
	Model* raw = g.get();
	models[m.get()] = std::move(g);
	return raw;
}

void GlSceneRenderer::Impl::uploadJoints(const std::vector<glm::mat4>& all)
{
	const int rows = std::max(1, int((all.size() + kJointsPerRow - 1) / kJointsPerRow));
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, joints);
	if (rows > jointRows) {
		jointRows = rows;
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, kJointsPerRow * 4, rows, 0, GL_RGBA, GL_FLOAT, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
	if (!all.empty()) {
		jointData.assign(size_t(rows) * kJointsPerRow, glm::mat4(1.f));
		std::copy(all.begin(), all.end(), jointData.begin());
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kJointsPerRow * 4, rows, GL_RGBA, GL_FLOAT, jointData.data());
	}
	glActiveTexture(GL_TEXTURE0);
}

const GlSceneRenderer::Impl::Program& GlSceneRenderer::Impl::programFor(const SceneDraw& d) const
{
	switch (d.shader) {
	case SceneDraw::Shader::Body: return body;
	case SceneDraw::Shader::Mesh: return mesh;
	case SceneDraw::Shader::Decal: return decal;
	case SceneDraw::Shader::Sprites: return sprites;
	case SceneDraw::Shader::MeshParticles: return meshParticles;
	}
	return mesh;
}

GlSceneRenderer::GlSceneRenderer() : m_impl(std::make_unique<Impl>()) {}
GlSceneRenderer::~GlSceneRenderer() = default;

bool GlSceneRenderer::init(Gl& gl, std::string& error)
{
	m_impl->gl = &gl;
	return m_impl->build(error);
}

void GlSceneRenderer::prepare(const SceneFrame& frame)
{
	Impl& r = *m_impl;
	const fx::RenderList& list = *frame.list;
	fx::AssetCache& assets = *frame.assets;
	r.draws.clear();
	m_drawCalls = 0;
	r.passSize = { frame.width, frame.height };
	// GL counts rows from the bottom
	r.inRect = frame.hasRect();
	r.corner = r.inRect ? glm::ivec2(frame.rect.x, int(frame.height) - frame.rect.y - frame.rect.w) : glm::ivec2(0);
	r.size = r.inRect ? glm::ivec2(frame.rect.z, frame.rect.w) : glm::ivec2(r.passSize);
	r.background = frame.background;

	if (assets.generation() != r.assetGeneration) {
		r.particleTextures.clear();
		r.assetGeneration = assets.generation();
	}
	for (auto it = r.models.begin(); it != r.models.end();)
		it = it->second->source.expired() ? r.models.erase(it) : std::next(it);

	ScenePlan& plan = r.plan;
	const bool liquid = std::any_of(list.batches.begin(), list.batches.end(),
		[](const fx::ParticleBatch& b) { return b.surface && b.count; });
	r.planner.plan(frame, plan, liquid && r.liquidReady());

	// The plan's clip space has WebGPU's depth, 0 at the near plane to 1 at
	// the far one; GL's runs from -1. z' = 2z - w keeps the depth values.
	CameraUBO ubo = plan.camera;
	glm::mat4 depth(1.f);
	depth[2][2] = 2.f;
	depth[3][2] = -1.f;
	ubo.viewProj = depth * ubo.viewProj;
	glBindBuffer(GL_UNIFORM_BUFFER, r.camera);
	glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ubo), &ubo);
	glBindBuffer(GL_UNIFORM_BUFFER, 0);

	r.uploadJoints(list.joints);

	std::map<const fx::Model*, Impl::Model*> resolved;
	for (const std::shared_ptr<const fx::Model>& m : plan.models) resolved[m.get()] = r.model(m);
	r.lineDrawIndex = r.surfaceDrawIndex = SIZE_MAX;
	for (size_t i = 0; i < plan.draws.size(); ++i) {
		const SceneDraw& s = plan.draws[i];
		if (i == plan.lineDrawIndex) r.lineDrawIndex = r.draws.size();
		if (i == plan.surfaceDrawIndex) r.surfaceDrawIndex = r.draws.size();
		Impl::Draw d{ &s, nullptr, r.white->tex, {} };
		if (s.shader == SceneDraw::Shader::Sprites) {
			d.texture = r.particleTexture(*s.texture, assets);
		} else {
			d.model = resolved[s.model];
			if (!d.model) continue;
			if (s.decal) {
				d.texture = r.particleTexture(*s.texture, assets);
				// the shader does not read the white one that stands for a missing map
				auto map = [&](const std::string& name) { return name.empty() ? r.white->tex : r.particleTexture(name, assets); };
				d.maps = { map(s.decal->reliefMap), map(s.decal->surfaceMap), map(s.decal->glowMap) };
			}
			if (s.image >= 0 && s.image < int(d.model->images.size()) && d.model->images[size_t(s.image)])
				d.texture = d.model->images[size_t(s.image)]->tex;
		}
		r.draws.push_back(d);
	}
	r.lineDrawIndex = std::min(r.lineDrawIndex, r.draws.size());
	r.surfaceDrawIndex = std::min(r.surfaceDrawIndex, r.draws.size());

	if (!plan.instances.empty()) {
		glBindBuffer(GL_ARRAY_BUFFER, r.instances);
		glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(plan.instances.size() * sizeof(ParticleInstance)), plan.instances.data(),
			GL_STREAM_DRAW);
	}
	r.lineCount = frame.lines ? uint32_t(frame.lines->size()) : 0;
	if (r.lineCount) {
		glBindBuffer(GL_ARRAY_BUFFER, r.lines);
		glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(r.lineCount * sizeof(fx::LineVertex)), frame.lines->data(), GL_STREAM_DRAW);
	}
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	if (!plan.surface.empty()) r.measureLiquid();
}

/// Whether liquid surfaces can be drawn in this frame's size.
bool GlSceneRenderer::Impl::liquidReady()
{
	if (!fluid.ready(*gl, size)) return false;
	std::string error;	// glProgram() has logged it
	return solid.id || program(solid, "solids", kGlMeshVS, kGlSolidFS, error);
}

/// What all programs read: the camera, and the joints on unit 1.
void GlSceneRenderer::Impl::bindShared() const
{
	glBindBufferBase(GL_UNIFORM_BUFFER, 0, camera);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, joints);
	glActiveTexture(GL_TEXTURE0);
}

void GlSceneRenderer::Impl::setPush(const Program& p, const SceneDraw& s) const
{
	const PushBlock& push = plan.pushes[s.push];
	glUniform4fv(p.pc, 8, &push[0].x);
	if (s.shader == SceneDraw::Shader::Decal) glUniform4fv(p.decal, kDecalRows, &plan.decals[s.decalBlock].rows[0].x);
	if (s.shader == SceneDraw::Shader::Mesh || s.shader == SceneDraw::Shader::Body || s.shader == SceneDraw::Shader::Decal) {
		glm::ivec4 info;
		std::memcpy(&info, &push[offsetof(MeshPush, info) / sizeof(glm::vec4)], sizeof(info));
		glUniform4iv(p.pcInfo, 1, &info.x);
	}
}

void GlSceneRenderer::Impl::drawMesh(const Draw& d) const
{
	glBindVertexArray(vaoMesh);
	meshAttribs(d.model->vertices, d.s->baseVertex, true);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, d.model->indices);
	glDrawElements(GL_TRIANGLES, GLsizei(d.s->count), GL_UNSIGNED_INT, offset(size_t(d.s->first) * 4));
}

void GlSceneRenderer::Impl::measureLiquid()
{
	fluid.measure(plan, corner, passSize, instances, [&] {
		bindShared();
		glUseProgram(solid.id);
		for (const Draw& d : draws) {
			if (!hidesLiquid(*d.s)) continue;
			setPush(solid, *d.s);
			glBindTexture(GL_TEXTURE_2D, d.texture);
			drawMesh(d);
		}
	});
}

void GlSceneRenderer::draw()
{
	Impl& r = *m_impl;
	// a viewport rect: draw only there, over the background, then give the
	// rest of the frame back whole
	if (r.inRect) {
		glViewport(r.corner.x, r.corner.y, r.size.x, r.size.y);
		glEnable(GL_SCISSOR_TEST);
		glScissor(r.corner.x, r.corner.y, r.size.x, r.size.y);
		glDepthMask(GL_TRUE);
		glClearColor(r.background.r, r.background.g, r.background.b, 1.f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	}
	struct Restore {
		glm::uvec2 size;
		bool on;
		~Restore()
		{
			if (!on) return;
			glViewport(0, 0, GLsizei(size.x), GLsizei(size.y));
			glDisable(GL_SCISSOR_TEST);
		}
	} restore{ r.passSize, r.inRect };
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDisable(GL_CULL_FACE);
	r.bindShared();

	GLuint boundProgram = 0, boundTexture = 0;
	auto use = [&](const Impl::Program& p) {
		if (boundProgram != p.id) {
			glUseProgram(p.id);
			boundProgram = p.id;
		}
	};
	auto bindTexture = [&](GLuint t) {
		if (boundTexture != t) {
			glBindTexture(GL_TEXTURE_2D, t);
			boundTexture = t;
		}
	};
	auto instanceAttribs = [&](GLuint loc, uint32_t firstInstance) {
		const GLsizei stride = sizeof(ParticleInstance);
		const size_t base = size_t(firstInstance) * stride;
		glBindBuffer(GL_ARRAY_BUFFER, r.instances);
		glVertexAttribPointer(loc, 4, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(ParticleInstance, posSize)));
		glVertexAttribPointer(loc + 1, 4, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(ParticleInstance, color)));
		glVertexAttribPointer(loc + 2, 4, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(ParticleInstance, velRot)));
		glVertexAttribPointer(loc + 3, 4, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(ParticleInstance, extra)));
	};
	auto drawLines = [&] {
		if (!r.lineCount) return;
		use(r.line);
		applyBlend(int(BlendMode::Alpha));
		glDepthMask(GL_FALSE);
		glBindVertexArray(r.vaoLine);
		glBindBuffer(GL_ARRAY_BUFFER, r.lines);
		glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(fx::LineVertex), offset(offsetof(fx::LineVertex, pos)));
		glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(fx::LineVertex), offset(offsetof(fx::LineVertex, color)));
		glDrawArrays(GL_LINES, 0, GLsizei(r.lineCount));
		++m_drawCalls;
	};
	auto drawSurface = [&] {
		if (r.plan.surface.empty()) return;
		applyBlend(int(BlendMode::Premultiplied));
		glDepthMask(GL_FALSE);
		r.fluid.draw();
		boundProgram = 0;
		++m_drawCalls;
	};

	for (size_t i = 0; i < r.draws.size(); ++i) {
		if (i == r.lineDrawIndex) drawLines();
		if (i == r.surfaceDrawIndex) drawSurface();
		const Impl::Draw& d = r.draws[i];
		const SceneDraw& s = *d.s;
		if (!s.instances) continue;
		const Impl::Program& p = r.programFor(s);
		use(p);
		applyBlend(s.blend);
		glDepthMask(s.depthWrite ? GL_TRUE : GL_FALSE);
		r.setPush(p, s);
		bindTexture(d.texture);
		switch (s.shader) {
		case SceneDraw::Shader::Sprites:
			glBindVertexArray(r.vaoSprites);
			instanceAttribs(0, s.firstInstance);
			glDrawArraysInstanced(GL_TRIANGLES, 0, GLsizei(s.count), GLsizei(s.instances));
			break;
		case SceneDraw::Shader::MeshParticles:
			glBindVertexArray(r.vaoMeshParticles);
			meshAttribs(d.model->vertices, s.baseVertex, false);
			instanceAttribs(3, s.firstInstance);
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, d.model->indices);
			glDrawElementsInstanced(GL_TRIANGLES, GLsizei(s.count), GL_UNSIGNED_INT, offset(size_t(s.first) * 4),
				GLsizei(s.instances));
			break;
		case SceneDraw::Shader::Decal:
			for (GLuint i = 0; i < d.maps.size(); ++i) {
				glActiveTexture(GL_TEXTURE2 + i);
				glBindTexture(GL_TEXTURE_2D, d.maps[i]);
			}
			glActiveTexture(GL_TEXTURE0);
			r.drawMesh(d);
			break;
		case SceneDraw::Shader::Mesh:
		case SceneDraw::Shader::Body:
			r.drawMesh(d);
			break;
		}
		++m_drawCalls;
	}
	if (r.lineDrawIndex >= r.draws.size()) drawLines();
	if (r.surfaceDrawIndex >= r.draws.size()) drawSurface();

	glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glDepthMask(GL_TRUE);
}

} // namespace fx::web
