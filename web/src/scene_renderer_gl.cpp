#include "scene_renderer_gl.h"

#include "fluid_renderer_gl.h"
#include "fx_gl_glsl.h"
#include "glow_renderer_gl.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <optional>
#include <span>
#include <string>

namespace fx::web {

namespace {

using fx::BlendMode;

/// Joint matrices a row of the joints texture (four RGBA32F texels each), as
/// fx.slang's jointAt() finds them.
constexpr int kJointsPerRow = 256;

/// Where fx.slang's blocks and textures are bound; GlFluidRenderer takes the
/// block bindings after these.
enum : GLuint { kCameraBinding = 0, kPushBinding = 1 };
enum : GLuint { kBaseUnit = 0, kJointsUnit = 1, kMapsUnit = 2 };
constexpr GlBinding kBindings[] = {
	{ "cam", kCameraBinding },
	{ "pc", kPushBinding },
	{ "baseTex", kBaseUnit },
	{ "joints", kJointsUnit },
	{ "reliefTex", kMapsUnit },
	{ "surfaceTex", kMapsUnit + 1 },
	{ "glowTex", kMapsUnit + 2 },
};

/// Pushes lie this far apart in their buffer: no GPU asks for more.
constexpr GLintptr kPushStride = 256;
static_assert(sizeof(PushBlock) <= kPushStride);

/// The attributes a vertex shader has for a model's vertices.
struct MeshAttribs {
	GLuint pos, normal;
	std::optional<GLuint> uv;
	struct Skin {
		GLuint joints, weights;
	};
	std::optional<Skin> skin;
};
// meshVS, bodyVS and solidVS have the same input
constexpr MeshAttribs kMeshAttribs{ glsl::meshVS.attribute("pos"), glsl::meshVS.attribute("normal"),
	glsl::meshVS.attribute("uv"),
	MeshAttribs::Skin{ glsl::meshVS.attribute("joints"), glsl::meshVS.attribute("weights") } };
constexpr MeshAttribs kDecalMeshAttribs{ glsl::decalVS.attribute("pos"), glsl::decalVS.attribute("normal"), {},
	MeshAttribs::Skin{ glsl::decalVS.attribute("joints"), glsl::decalVS.attribute("weights") } };
constexpr MeshAttribs kParticleMeshAttribs{ glsl::particleMeshVS.attribute("pos"),
	glsl::particleMeshVS.attribute("normal"), glsl::particleMeshVS.attribute("uv"), {} };

// and those that advance per instance, in the order of the struct they read:
// ParticleInstance, DecalBlock
constexpr GLuint kSpriteInstance[] = { glsl::particleVS.attribute("posSize"), glsl::particleVS.attribute("color"),
	glsl::particleVS.attribute("velRot"), glsl::particleVS.attribute("extra") };
// a ribbon's point, and the next one
constexpr GLuint kRibbonInstance[] = { glsl::ribbonVS.attribute("posSize"), glsl::ribbonVS.attribute("color"),
	glsl::ribbonVS.attribute("velRot"), glsl::ribbonVS.attribute("extra") };
constexpr GLuint kRibbonNext[] = { glsl::ribbonVS.attribute("posSize2"), glsl::ribbonVS.attribute("color2"),
	glsl::ribbonVS.attribute("velRot2"), glsl::ribbonVS.attribute("extra2") };
constexpr GLuint kMeshInstance[] = { glsl::particleMeshVS.attribute("posSize"),
	glsl::particleMeshVS.attribute("color"), glsl::particleMeshVS.attribute("rotation"),
	glsl::particleMeshVS.attribute("extra") };
constexpr GLuint kDecalInstance[] = { glsl::decalVS.attribute("row0"), glsl::decalVS.attribute("row1"),
	glsl::decalVS.attribute("row2"), glsl::decalVS.attribute("color"), glsl::decalVS.attribute("params"),
	glsl::decalVS.attribute("tile"), glsl::decalVS.attribute("surface") };
static_assert(sizeof(ParticleInstance) == std::size(kSpriteInstance) * sizeof(glm::vec4));
static_assert(sizeof(ParticleInstance) == std::size(kRibbonInstance) * sizeof(glm::vec4));
static_assert(sizeof(ParticleInstance) == std::size(kRibbonNext) * sizeof(glm::vec4));
static_assert(sizeof(ParticleInstance) == std::size(kMeshInstance) * sizeof(glm::vec4));
static_assert(sizeof(DecalBlock) == std::size(kDecalInstance) * sizeof(glm::vec4));

constexpr GLuint kLinePos = glsl::lineVS.attribute("pos"), kLineColor = glsl::lineVS.attribute("color");

const void* offset(size_t bytes)
{
	return reinterpret_cast<const void*>(bytes);
}

/// Turns the attributes of a model's vertices on in the bound vertex array.
void enableAttribs(const MeshAttribs& at)
{
	glEnableVertexAttribArray(at.pos);
	glEnableVertexAttribArray(at.normal);
	if (at.uv) glEnableVertexAttribArray(*at.uv);
	if (at.skin) {
		glEnableVertexAttribArray(at.skin->joints);
		glEnableVertexAttribArray(at.skin->weights);
	}
}

/// The same for those of an instance.
void enableInstanceAttribs(std::span<const GLuint> at)
{
	for (GLuint a : at) {
		glEnableVertexAttribArray(a);
		glVertexAttribDivisor(a, 1);
	}
}

/// Points them at instance `first` of a buffer of structs of vec4.
void setInstanceAttribs(std::span<const GLuint> at, GLuint buffer, uint32_t first)
{
	const size_t stride = at.size() * sizeof(glm::vec4);
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	for (size_t i = 0; i < at.size(); ++i)
		glVertexAttribPointer(at[i], 4, GL_FLOAT, GL_FALSE, GLsizei(stride), offset(first * stride + i * sizeof(glm::vec4)));
}

/// Points the bound vertex array at a model's vertices.
void setAttribs(const MeshAttribs& at, GLuint buffer, int32_t baseVertex)
{
	const GLsizei stride = sizeof(fx::ModelVertex);
	const size_t base = size_t(std::max(baseVertex, 0)) * stride;
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	glVertexAttribPointer(at.pos, 3, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(fx::ModelVertex, pos)));
	glVertexAttribPointer(at.normal, 3, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(fx::ModelVertex, normal)));
	if (at.uv) glVertexAttribPointer(*at.uv, 2, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(fx::ModelVertex, uv)));
	if (at.skin) {
		glVertexAttribIPointer(at.skin->joints, 4, GL_UNSIGNED_SHORT, stride, offset(base + offsetof(fx::ModelVertex, joints)));
		glVertexAttribPointer(at.skin->weights, 4, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(fx::ModelVertex, weights)));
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
	glm::uvec2 frameSize{ 0 };
	fx::Glow glow;	///< on: prepare() has drawn the scene, and its picture goes there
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
	/// A plan draw with this context's buffers and texture.
	struct Draw {
		const SceneDraw* s;
		const Model* model;	///< null for sprites and ribbons
		GLuint texture;
		std::array<GLuint, 3> maps;	///< decals: relief, surface and glow
	};

	Gl* gl = nullptr;
	// programs
	GLuint line = 0, mesh = 0, body = 0, decal = 0, sprites = 0, ribbons = 0, meshParticles = 0;
	GLuint floor = 0;	///< raises what is below 0 to 0, in a target of floats
	GLuint solid = 0;	///< a mesh's depth, for GlFluidRenderer; built with the first liquid
	GLuint vaoLine = 0, vaoMesh = 0, vaoDecal = 0, vaoSprites = 0, vaoRibbons = 0, vaoMeshParticles = 0;
	GLuint vaoNone = 0;	///< no attributes: a triangle by its vertex numbers
	GLuint camera = 0, pushes = 0, instances = 0, decals = 0, lines = 0, joints = 0;
	std::vector<uint8_t> pushData;
	int jointRows = 0;
	std::vector<glm::mat4> jointData;
	std::unique_ptr<Texture> white;

	std::map<std::string, std::unique_ptr<Texture>> particleTextures;
	std::map<const fx::Model*, std::unique_ptr<Model>> models;
	uint64_t assetGeneration = 0;
	ScenePlanner planner;
	GlFluidRenderer fluid;
	GlGlowRenderer glows;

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
			const GLuint vaos[] = { vaoLine, vaoMesh, vaoDecal, vaoSprites, vaoRibbons, vaoMeshParticles, vaoNone };
			glDeleteVertexArrays(GLsizei(std::size(vaos)), vaos);
		}
		if (camera) {
			const GLuint buffers[] = { camera, pushes, instances, decals, lines };
			glDeleteBuffers(GLsizei(std::size(buffers)), buffers);
		}
		if (joints) glDeleteTextures(1, &joints);
		for (GLuint p : { line, mesh, body, decal, sprites, ribbons, meshParticles, floor, solid })
			if (p) glDeleteProgram(p);
	}

	bool build(std::string& error);
	std::unique_ptr<Texture> texture(const fx::ModelImage& img, bool srgb);
	GLuint particleTexture(const std::string& name, fx::AssetCache& assets);
	Model* model(const std::shared_ptr<const fx::Model>& m);
	void uploadJoints(const std::vector<glm::mat4>& all);
	GLuint programFor(const SceneDraw& d) const;
	bool liquidReady();
	void bindShared() const;
	void setPush(const SceneDraw& s) const;
	void drawMesh(const Draw& d) const;
	/// `at`: the scene's corner in the Gl's target, of `target` pixels.
	void measureLiquid(glm::ivec2 at, glm::uvec2 target);
	/// The scene in the bound target, whose viewport is the scene's: how many draws.
	size_t drawScene();
};

bool GlSceneRenderer::Impl::build(std::string& error)
{
	auto program = [&](GLuint& p, const char* label, const GlStage& vs, const GlStage& fs) {
		p = glProgram(label, vs, fs, kBindings);
		if (!p) error = std::string("the WebGL ") + label + " shader did not build";
		return p != 0;
	};
	if (!program(line, "lines", glsl::lineVS, glsl::lineFS) || !program(mesh, "mesh", glsl::meshVS, glsl::meshFS)
		|| !program(body, "body", glsl::bodyVS, glsl::bodyFS) || !program(decal, "decal", glsl::decalVS, glsl::decalFS)
		|| !program(sprites, "sprites", glsl::particleVS, glsl::particleFS)
		|| !program(ribbons, "ribbons", glsl::ribbonVS, glsl::ribbonFS)
		|| !program(meshParticles, "mesh particles", glsl::particleMeshVS, glsl::particleMeshFS)
		|| !program(floor, "floor", glsl::floorVS, glsl::floorFS))
		return false;

	glGenBuffers(1, &camera);
	glBindBuffer(GL_UNIFORM_BUFFER, camera);
	glBufferData(GL_UNIFORM_BUFFER, sizeof(CameraUBO), nullptr, GL_DYNAMIC_DRAW);
	glBindBuffer(GL_UNIFORM_BUFFER, 0);
	for (GLuint* b : { &pushes, &instances, &decals, &lines }) glGenBuffers(1, b);

	// vertex arrays: which attributes each kind of draw reads, and which
	// advance per instance; the pointers are set per draw
	for (GLuint* v : { &vaoLine, &vaoMesh, &vaoDecal, &vaoSprites, &vaoRibbons, &vaoMeshParticles, &vaoNone }) glGenVertexArrays(1, v);
	glBindVertexArray(vaoLine);
	glEnableVertexAttribArray(kLinePos);
	glEnableVertexAttribArray(kLineColor);
	glBindVertexArray(vaoMesh);
	enableAttribs(kMeshAttribs);
	glBindVertexArray(vaoDecal);
	enableAttribs(kDecalMeshAttribs);
	enableInstanceAttribs(kDecalInstance);
	glBindVertexArray(vaoSprites);
	enableInstanceAttribs(kSpriteInstance);
	glBindVertexArray(vaoRibbons);
	enableInstanceAttribs(kRibbonInstance);
	enableInstanceAttribs(kRibbonNext);
	glBindVertexArray(vaoMeshParticles);
	enableAttribs(kParticleMeshAttribs);
	enableInstanceAttribs(kMeshInstance);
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
	glActiveTexture(GL_TEXTURE0 + kJointsUnit);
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

GLuint GlSceneRenderer::Impl::programFor(const SceneDraw& d) const
{
	switch (d.shader) {
	case SceneDraw::Shader::Body: return body;
	case SceneDraw::Shader::Mesh: return mesh;
	case SceneDraw::Shader::Decal: return decal;
	case SceneDraw::Shader::Sprites: return sprites;
	case SceneDraw::Shader::Ribbons: return ribbons;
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

void GlSceneRenderer::prepare(const SceneFrame& asked)
{
	Impl& r = *m_impl;
	SceneFrame frame = asked;
	const fx::RenderList& list = *frame.list;
	fx::AssetCache& assets = *frame.assets;
	r.draws.clear();
	m_drawCalls = 0;
	r.frameSize = { frame.width, frame.height };
	// GL counts rows from the bottom
	r.inRect = frame.hasRect();
	r.corner = r.inRect ? glm::ivec2(frame.rect.x, int(frame.height) - frame.rect.y - frame.rect.w) : glm::ivec2(0);
	r.size = r.inRect ? glm::ivec2(frame.rect.z, frame.rect.w) : glm::ivec2(r.frameSize);
	r.background = frame.background;
	const bool room = r.size.x > 0 && r.size.y > 0;
	if (frame.glow.on() && !(room && r.glows.ready(*r.gl, r.size))) frame.glow = {};
	r.glow = frame.glow;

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

	if (!plan.pushes.empty()) {
		r.pushData.resize(plan.pushes.size() * kPushStride);
		for (size_t i = 0; i < plan.pushes.size(); ++i)
			std::memcpy(r.pushData.data() + i * kPushStride, plan.pushes[i].data(), sizeof(PushBlock));
		glBindBuffer(GL_UNIFORM_BUFFER, r.pushes);
		glBufferData(GL_UNIFORM_BUFFER, GLsizeiptr(r.pushData.size()), r.pushData.data(), GL_STREAM_DRAW);
		glBindBuffer(GL_UNIFORM_BUFFER, 0);
	}

	std::map<const fx::Model*, Impl::Model*> resolved;
	for (const std::shared_ptr<const fx::Model>& m : plan.models) resolved[m.get()] = r.model(m);
	r.lineDrawIndex = r.surfaceDrawIndex = SIZE_MAX;
	for (size_t i = 0; i < plan.draws.size(); ++i) {
		const SceneDraw& s = plan.draws[i];
		if (i == plan.lineDrawIndex) r.lineDrawIndex = r.draws.size();
		if (i == plan.surfaceDrawIndex) r.surfaceDrawIndex = r.draws.size();
		Impl::Draw d{ &s, nullptr, r.white->tex, {} };
		if (s.shader == SceneDraw::Shader::Sprites || s.shader == SceneDraw::Shader::Ribbons) {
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
	if (!plan.decals.empty()) {
		glBindBuffer(GL_ARRAY_BUFFER, r.decals);
		glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(plan.decals.size() * sizeof(DecalBlock)), plan.decals.data(), GL_STREAM_DRAW);
	}
	r.lineCount = frame.lines ? uint32_t(frame.lines->size()) : 0;
	if (r.lineCount) {
		glBindBuffer(GL_ARRAY_BUFFER, r.lines);
		glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(r.lineCount * sizeof(fx::LineVertex)), frame.lines->data(), GL_STREAM_DRAW);
	}
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	if (!r.glow.on()) {
		if (!plan.surface.empty()) r.measureLiquid(r.corner, r.frameSize);
		return;
	}
	// the whole scene in a picture of its own: draw() has only to show it
	r.glows.begin(frame.background);
	if (!plan.surface.empty()) r.measureLiquid(glm::ivec2(0), r.size);
	m_drawCalls = r.drawScene();
	r.glows.spread(r.glow);
}

/// Whether liquid surfaces can be drawn in this frame's size.
bool GlSceneRenderer::Impl::liquidReady()
{
	if (!fluid.ready(*gl, size)) return false;
	if (!solid) solid = glProgram("solids", glsl::solidVS, glsl::solidFS, kBindings);
	return solid != 0;
}

/// What all programs read: the camera and the joints.
void GlSceneRenderer::Impl::bindShared() const
{
	glBindBufferBase(GL_UNIFORM_BUFFER, kCameraBinding, camera);
	glActiveTexture(GL_TEXTURE0 + kJointsUnit);
	glBindTexture(GL_TEXTURE_2D, joints);
	glActiveTexture(GL_TEXTURE0);
}

void GlSceneRenderer::Impl::setPush(const SceneDraw& s) const
{
	glBindBufferRange(GL_UNIFORM_BUFFER, kPushBinding, pushes, GLintptr(s.push) * kPushStride, sizeof(PushBlock));
}

void GlSceneRenderer::Impl::drawMesh(const Draw& d) const
{
	glBindVertexArray(vaoMesh);
	setAttribs(kMeshAttribs, d.model->vertices, d.s->baseVertex);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, d.model->indices);
	glDrawElements(GL_TRIANGLES, GLsizei(d.s->count), GL_UNSIGNED_INT, offset(size_t(d.s->first) * 4));
}

void GlSceneRenderer::Impl::measureLiquid(glm::ivec2 at, glm::uvec2 target)
{
	fluid.measure(plan, at, target, instances, [&] {
		bindShared();
		glUseProgram(solid);
		for (const Draw& d : draws) {
			if (!hidesLiquid(*d.s)) continue;
			setPush(*d.s);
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
	} restore{ r.frameSize, r.inRect };
	if (r.glow.on()) r.glows.draw(r.glow, r.corner);
	else m_drawCalls = r.drawScene();
}

size_t GlSceneRenderer::Impl::drawScene()
{
	size_t drawCalls = 0;
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDisable(GL_CULL_FACE);
	bindShared();

	GLuint boundProgram = 0, boundTexture = 0;
	auto use = [&](GLuint p) {
		if (boundProgram != p) {
			glUseProgram(p);
			boundProgram = p;
		}
	};
	auto bindTexture = [&](GLuint t) {
		if (boundTexture != t) {
			glBindTexture(GL_TEXTURE_2D, t);
			boundTexture = t;
		}
	};
	// A target of floats keeps what a subtract draw takes below 0, where the
	// canvas stops: raise that before the next draw of another kind.
	bool belowZero = false;
	auto keepAboveZero = [&](bool subtracts) {
		if (belowZero && !subtracts) {
			use(floor);
			glEnable(GL_BLEND);
			glBlendEquation(GL_MAX);
			glDepthMask(GL_FALSE);
			glDepthFunc(GL_ALWAYS);
			glBindVertexArray(vaoNone);
			glDrawArrays(GL_TRIANGLES, 0, 3);
			glDepthFunc(GL_LEQUAL);
			++drawCalls;
		}
		belowZero = glow.on() && subtracts;
	};
	auto drawLines = [&] {
		if (!lineCount) return;
		keepAboveZero(false);
		use(line);
		applyBlend(int(BlendMode::Alpha));
		glDepthMask(GL_FALSE);
		glBindVertexArray(vaoLine);
		glBindBuffer(GL_ARRAY_BUFFER, lines);
		glVertexAttribPointer(kLinePos, 3, GL_FLOAT, GL_FALSE, sizeof(fx::LineVertex), offset(offsetof(fx::LineVertex, pos)));
		glVertexAttribPointer(kLineColor, 4, GL_FLOAT, GL_FALSE, sizeof(fx::LineVertex), offset(offsetof(fx::LineVertex, color)));
		glDrawArrays(GL_LINES, 0, GLsizei(lineCount));
		++drawCalls;
	};
	auto drawSurface = [&] {
		if (plan.surface.empty()) return;
		keepAboveZero(false);
		applyBlend(int(BlendMode::Premultiplied));
		glDepthMask(GL_FALSE);
		fluid.draw();
		boundProgram = 0;
		++drawCalls;
	};

	for (size_t i = 0; i < draws.size(); ++i) {
		if (i == lineDrawIndex) drawLines();
		if (i == surfaceDrawIndex) drawSurface();
		const Draw& d = draws[i];
		const SceneDraw& s = *d.s;
		if (!s.instances) continue;
		keepAboveZero(s.blend == int(BlendMode::Subtract));
		use(programFor(s));
		applyBlend(s.blend);
		glDepthMask(s.depthWrite ? GL_TRUE : GL_FALSE);
		setPush(s);
		bindTexture(d.texture);
		switch (s.shader) {
		case SceneDraw::Shader::Sprites:
			glBindVertexArray(vaoSprites);
			setInstanceAttribs(kSpriteInstance, instances, s.firstInstance);
			glDrawArraysInstanced(GL_TRIANGLES, 0, GLsizei(s.count), GLsizei(s.instances));
			break;
		case SceneDraw::Shader::Ribbons:
			glBindVertexArray(vaoRibbons);
			setInstanceAttribs(kRibbonInstance, instances, s.firstInstance);
			setInstanceAttribs(kRibbonNext, instances, s.firstInstance + 1);
			glDrawArraysInstanced(GL_TRIANGLES, 0, GLsizei(s.count), GLsizei(s.instances));
			break;
		case SceneDraw::Shader::MeshParticles:
			glBindVertexArray(vaoMeshParticles);
			setAttribs(kParticleMeshAttribs, d.model->vertices, s.baseVertex);
			setInstanceAttribs(kMeshInstance, instances, s.firstInstance);
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, d.model->indices);
			glDrawElementsInstanced(GL_TRIANGLES, GLsizei(s.count), GL_UNSIGNED_INT, offset(size_t(s.first) * 4),
				GLsizei(s.instances));
			break;
		case SceneDraw::Shader::Decal:
			for (GLuint i = 0; i < d.maps.size(); ++i) {
				glActiveTexture(GL_TEXTURE0 + kMapsUnit + i);
				glBindTexture(GL_TEXTURE_2D, d.maps[i]);
			}
			glActiveTexture(GL_TEXTURE0);
			glBindVertexArray(vaoDecal);
			setAttribs(kDecalMeshAttribs, d.model->vertices, s.baseVertex);
			setInstanceAttribs(kDecalInstance, decals, s.decalBlock);
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, d.model->indices);
			glDrawElementsInstanced(GL_TRIANGLES, GLsizei(s.count), GL_UNSIGNED_INT, offset(size_t(s.first) * 4), 1);
			break;
		case SceneDraw::Shader::Mesh:
		case SceneDraw::Shader::Body:
			drawMesh(d);
			break;
		}
		++drawCalls;
	}
	if (lineDrawIndex >= draws.size()) drawLines();
	if (surfaceDrawIndex >= draws.size()) drawSurface();
	keepAboveZero(false);

	glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glDepthMask(GL_TRUE);
	return drawCalls;
}

} // namespace fx::web
