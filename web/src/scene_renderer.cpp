#include "scene_renderer.h"

#include "fluid_renderer.h"
#include "fx_web_sfxpkg.h"
#include "glow_renderer.h"

#include <sfx/wgpu.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <optional>

namespace fx::web {

namespace {

using fx::BlendMode;

/// A draw's push block lives in its own slot of one uniform buffer, bound
/// with a dynamic offset: WebGPU has no push constants.
constexpr uint32_t kPushStride = 256;
static_assert(sizeof(PushBlock) <= kPushStride);

bool writesDepth(BlendMode blend)
{
	return blend == BlendMode::Cutout;
}

constexpr int kKeepHigher = fx::kBlendModeCount;	///< the higher of the two, for the floor pass

/// Colour blending for -1 (opaque), a BlendMode or kKeepHigher, as Renderer3D's blendTarget().
sfx::BlendTarget blendTarget(int blend)
{
	using F = sfx::BlendFactor;
	sfx::BlendTarget t;
	if (blend < 0 || BlendMode(blend) == BlendMode::Cutout) return t;
	t.enable = 1;
	if (blend == kKeepHigher) {
		t.srcColor = t.dstColor = t.srcAlpha = t.dstAlpha = F::One;
		t.colorOp = t.alphaOp = sfx::BlendOp::Max;
		return t;
	}
	t.srcAlpha = F::One;
	t.dstAlpha = F::OneMinusSrcAlpha;
	switch (BlendMode(blend)) {
	case BlendMode::Alpha:
		t.srcColor = F::SrcAlpha;
		t.dstColor = F::OneMinusSrcAlpha;
		break;
	case BlendMode::Additive:
		t.srcColor = F::SrcAlpha;
		t.dstColor = F::One;
		t.dstAlpha = F::One;
		break;
	case BlendMode::Premultiplied:
		t.srcColor = F::One;
		t.dstColor = F::OneMinusSrcAlpha;
		break;
	case BlendMode::Multiply:
		t.srcColor = F::DstColor;
		t.dstColor = F::Zero;
		t.srcAlpha = F::Zero;
		t.dstAlpha = F::One;
		break;
	case BlendMode::Screen:
		t.srcColor = F::One;
		t.dstColor = F::OneMinusSrcColor;
		break;
	case BlendMode::Subtract:
		t.colorOp = sfx::BlendOp::ReverseSubtract;
		t.srcColor = F::SrcAlpha;
		t.dstColor = F::One;
		t.srcAlpha = F::Zero;
		t.dstAlpha = F::One;
		break;
	case BlendMode::Cutout: break;
	}
	return t;
}

// Vertex layouts, matched to the shaders' inputs by semantic, as Renderer3D's:
// the second buffer is the particles' or the decals', an instance each.
using Format = wgpu::VertexFormat;
constexpr wgpu::VertexStepMode kPerInstance = wgpu::VertexStepMode::Instance;

const sfx::wgpu::VertexBuffer kLineBuffers[] = { { sizeof(fx::LineVertex) } };
const sfx::wgpu::VertexAttribute kLineAttributes[] = {
	{ "POSITION", 0, 0, offsetof(fx::LineVertex, pos), Format::Float32x3 },
	{ "COLOR", 0, 0, offsetof(fx::LineVertex, color), Format::Float32x4 },
};
const sfx::wgpu::VertexBuffer kSpriteBuffers[] = { { sizeof(ParticleInstance), kPerInstance } };
const sfx::wgpu::VertexAttribute kSpriteAttributes[] = {
	{ "PARTICLE", 0, 0, offsetof(ParticleInstance, posSize), Format::Float32x4 },
	{ "PARTICLE", 1, 0, offsetof(ParticleInstance, color), Format::Float32x4 },
	{ "PARTICLE", 2, 0, offsetof(ParticleInstance, velRot), Format::Float32x4 },
	{ "PARTICLE", 3, 0, offsetof(ParticleInstance, extra), Format::Float32x4 },
};
/// A ribbon's points are particles; the second buffer is one point on.
const sfx::wgpu::VertexBuffer kRibbonBuffers[] = { { sizeof(ParticleInstance), kPerInstance }, { sizeof(ParticleInstance), kPerInstance } };
const sfx::wgpu::VertexAttribute kRibbonAttributes[] = {
	{ "PARTICLE", 0, 0, offsetof(ParticleInstance, posSize), Format::Float32x4 },
	{ "PARTICLE", 1, 0, offsetof(ParticleInstance, color), Format::Float32x4 },
	{ "PARTICLE", 2, 0, offsetof(ParticleInstance, velRot), Format::Float32x4 },
	{ "PARTICLE", 3, 0, offsetof(ParticleInstance, extra), Format::Float32x4 },
	{ "NEXT", 0, 1, offsetof(ParticleInstance, posSize), Format::Float32x4 },
	{ "NEXT", 1, 1, offsetof(ParticleInstance, color), Format::Float32x4 },
	{ "NEXT", 2, 1, offsetof(ParticleInstance, velRot), Format::Float32x4 },
	{ "NEXT", 3, 1, offsetof(ParticleInstance, extra), Format::Float32x4 },
};
/// A model's, and the particles'. A pass takes the ones it reads.
const sfx::wgpu::VertexBuffer kMeshBuffers[] = { { sizeof(fx::ModelVertex) }, { sizeof(ParticleInstance), kPerInstance } };
const sfx::wgpu::VertexAttribute kMeshAttributes[] = {
	{ "POSITION", 0, 0, offsetof(fx::ModelVertex, pos), Format::Float32x3 },
	{ "NORMAL", 0, 0, offsetof(fx::ModelVertex, normal), Format::Float32x3 },
	{ "TEXCOORD", 0, 0, offsetof(fx::ModelVertex, uv), Format::Float32x2 },
	{ "BLENDINDICES", 0, 0, offsetof(fx::ModelVertex, joints), Format::Uint16x4 },
	{ "BLENDWEIGHT", 0, 0, offsetof(fx::ModelVertex, weights), Format::Float32x4 },
	{ "PARTICLE", 0, 1, offsetof(ParticleInstance, posSize), Format::Float32x4 },
	{ "PARTICLE", 1, 1, offsetof(ParticleInstance, color), Format::Float32x4 },
	{ "PARTICLE", 2, 1, offsetof(ParticleInstance, velRot), Format::Float32x4 },
	{ "PARTICLE", 3, 1, offsetof(ParticleInstance, extra), Format::Float32x4 },
};
const sfx::wgpu::VertexBuffer kDecalBuffers[] = { { sizeof(fx::ModelVertex) }, { sizeof(DecalBlock), kPerInstance } };
const sfx::wgpu::VertexAttribute kDecalAttributes[] = {
	{ "POSITION", 0, 0, offsetof(fx::ModelVertex, pos), Format::Float32x3 },
	{ "NORMAL", 0, 0, offsetof(fx::ModelVertex, normal), Format::Float32x3 },
	{ "BLENDINDICES", 0, 0, offsetof(fx::ModelVertex, joints), Format::Uint16x4 },
	{ "BLENDWEIGHT", 0, 0, offsetof(fx::ModelVertex, weights), Format::Float32x4 },
	{ "DECAL", 0, 1, offsetof(DecalBlock, rows) + 0 * sizeof(glm::vec4), Format::Float32x4 },
	{ "DECAL", 1, 1, offsetof(DecalBlock, rows) + 1 * sizeof(glm::vec4), Format::Float32x4 },
	{ "DECAL", 2, 1, offsetof(DecalBlock, rows) + 2 * sizeof(glm::vec4), Format::Float32x4 },
	{ "DECAL", 3, 1, offsetof(DecalBlock, color), Format::Float32x4 },
	{ "DECAL", 4, 1, offsetof(DecalBlock, params), Format::Float32x4 },
	{ "DECAL", 5, 1, offsetof(DecalBlock, tile), Format::Float32x4 },
	{ "DECAL", 6, 1, offsetof(DecalBlock, surface), Format::Float32x4 },
};

/// The passes of fx_web.slang: the shaders a SceneDraw asks for, in
/// SceneDraw::Shader's order, and what the renderer draws besides.
enum PassId : uint8_t { Mesh, Body, Decal, Sprites, Ribbons, MeshParticles, Solid, Line, Fill, Floor, kPassCount };
static_assert(int(SceneDraw::Shader::MeshParticles) == MeshParticles);

struct PassInfo {
	const char* technique;
	std::span<const sfx::wgpu::VertexBuffer> buffers;
	std::span<const sfx::wgpu::VertexAttribute> attributes;
	bool textured;	///< each draw sets the texture's group
};
const PassInfo kPasses[kPassCount] = {
	{ "mesh", kMeshBuffers, kMeshAttributes, true },
	{ "body", kMeshBuffers, kMeshAttributes, true },
	{ "decal", kDecalBuffers, kDecalAttributes, true },
	{ "particle", kSpriteBuffers, kSpriteAttributes, true },
	{ "ribbon", kRibbonBuffers, kRibbonAttributes, true },
	{ "particleMesh", kMeshBuffers, kMeshAttributes, true },
	{ "solid", kMeshBuffers, kMeshAttributes, true },
	{ "line", kLineBuffers, kLineAttributes, false },
	{ "fill", {}, {}, false },
	{ "floor", {}, {}, false },
};
/// The groups a draw sets itself. The others hold the same for all of a pass.
constexpr uint32_t kTextureGroup = 1, kDecalMapGroup = 2;

} // namespace

struct SceneRenderer::Impl {
	struct Texture {
		wgpu::Texture tex;
		wgpu::BindGroup group;
	};
	struct Model {
		std::weak_ptr<const fx::Model> source;
		wgpu::Buffer vertices, indices;
		std::vector<std::unique_ptr<Texture>> images;
	};
	struct Pass {
		const sfx::PassRec* rec = nullptr;
		std::vector<wgpu::BindGroup> groups;	///< null where each draw sets its own
		uint32_t pushGroup = sfx::kNone;
	};
	/// One draw, worked out in prepare().
	struct Draw {
		wgpu::RenderPipeline pipeline;
		PassId pass;
		Model* model;	///< null for sprites and ribbons
		const wgpu::BindGroup* texture;
		const wgpu::BindGroup* maps;	///< decals: the surface maps
		uint32_t push;	///< byte offset of its push slot
		uint32_t first, count;	///< index range (meshes), vertices (sprites)
		int32_t baseVertex;
		uint32_t firstInstance, instances;
		bool hidesLiquid, subtracts;
	};
	Gpu* gpu = nullptr;
	std::optional<sfx::wgpu::Effect> effect;
	std::array<Pass, kPassCount> passes;
	/// What draws the scene into one kind of target.
	struct Pipelines {
		wgpu::RenderPipeline line, meshOpaque, body, particleMeshSolid;
		std::array<wgpu::RenderPipeline, fx::kBlendModeCount> mesh, decal, particle, ribbon, particleMesh;
	};
	Pipelines onCanvas;
	std::optional<Pipelines> onFloats;	///< made by the first effect that glows
	const Pipelines* use = &onCanvas;	///< this frame's
	wgpu::RenderPipeline fill;
	wgpu::RenderPipeline floor;	///< raises what is below 0 to 0, in a target of floats
	wgpu::RenderPipeline solid;	///< a mesh's depth, in FluidRenderer's measuring pass
	wgpu::Sampler sampler;
	std::unique_ptr<Texture> white;

	wgpu::Buffer camera, joints, pushes, instances, decals, lines;
	size_t jointsCapacity = 0, pushesCapacity = 0, instancesCapacity = 0, decalsCapacity = 0, linesCapacity = 0;
	bool groupsStale = true;	///< the passes' groups name a buffer that was replaced

	std::map<std::string, std::unique_ptr<Texture>> particleTextures;	///< and decals'
	std::map<std::array<std::string, 3>, wgpu::BindGroup> decalMaps;	///< by the names of the maps
	std::map<const fx::Model*, std::unique_ptr<Model>> models;
	uint64_t assetGeneration = 0;
	ScenePlanner planner;
	FluidRenderer fluid;
	GlowRenderer glow;
	PassTarget floats;	///< the scene's, when it glows

	// the editor's viewport: a rect of the pass, filled with the background
	uint32_t fillPush = 0;	///< the slot with its colour
	bool inRect = false;
	glm::uvec2 corner{ 0 }, size{ 0 };	///< the scene's part of the frame
	glm::uvec2 frameSize{ 0 };
	bool glowing = false;	///< prepare() has drawn the scene, and its picture goes there

	// this frame
	ScenePlan plan;
	std::vector<Draw> draws;
	std::vector<uint8_t> pushData;
	uint32_t lineCount = 0;
	size_t lineDrawIndex = 0;	///< lines go in after the body meshes
	size_t surfaceDrawIndex = 0;	///< the liquid goes in before draws[surfaceDrawIndex]

	bool build(std::string& error);
	wgpu::RenderPipeline pipeline(PassId pass, int blend, bool depthWrite, wgpu::TextureFormat format);
	Pipelines pipelines(wgpu::TextureFormat format);
	void makeGroups();
	void usePass(const wgpu::RenderPassEncoder& pass, PassId id) const;
	void usePush(const wgpu::RenderPassEncoder& pass, PassId id, uint32_t offset) const;
	wgpu::Buffer buffer(size_t bytes, wgpu::BufferUsage usage, const char* label);
	void ensure(wgpu::Buffer& buf, size_t& capacity, size_t bytes, wgpu::BufferUsage usage, const char* label);
	std::unique_ptr<Texture> texture(const fx::ModelImage& img, bool srgb);
	Texture* particleTexture(const std::string& name, fx::AssetCache& assets);
	const wgpu::BindGroup& mapsOf(const fx::DecalDraw& d, fx::AssetCache& assets);
	Model* model(const std::shared_ptr<const fx::Model>& m);
	const wgpu::RenderPipeline& pipelineFor(const SceneDraw& d) const;
	void measureLiquid(PassTarget& target, glm::uvec2 at);
	/// The scene in the target's pass, whose viewport is the scene's: how
	/// many draws. `again` sets that up after the pass was split.
	size_t drawScene(PassTarget& target, const std::function<void(const wgpu::RenderPassEncoder&)>& again);
	/// Sets the frame's viewport and scissor to the scene's part of it.
	void enterRect(const wgpu::RenderPassEncoder& pass) const;
	void leaveRect(const wgpu::RenderPassEncoder& pass) const;
};

wgpu::Buffer SceneRenderer::Impl::buffer(size_t bytes, wgpu::BufferUsage usage, const char* label)
{
	wgpu::BufferDescriptor d{};
	d.label = label;
	d.size = (bytes + 3) & ~size_t(3);
	d.usage = usage | wgpu::BufferUsage::CopyDst;
	return gpu->device().CreateBuffer(&d);
}

void SceneRenderer::Impl::ensure(wgpu::Buffer& buf, size_t& capacity, size_t bytes, wgpu::BufferUsage usage, const char* label)
{
	if (buf && capacity >= bytes) return;
	capacity = std::max(bytes, capacity * 2);
	buf = buffer(capacity, usage, label);
}

wgpu::RenderPipeline SceneRenderer::Impl::pipeline(PassId id, int blend, bool depthWrite, wgpu::TextureFormat format)
{
	const PassInfo& info = kPasses[id];
	sfx::StateOverride state;
	state.targets[0] = blendTarget(blend);
	state.depthWrite = depthWrite;
	sfx::wgpu::PipelineDesc d;
	const wgpu::TextureFormat sums[] = { FluidRenderer::kSumFormat, FluidRenderer::kSumFormat };
	static_assert(std::size(sums) == FluidRenderer::kSumTargets);
	const bool measuring = id == Solid;
	if (measuring) d.colorFormats = sums;
	else d.colorFormats = { &format, 1 };
	d.depthFormat = PassTarget::kDepthFormat;
	d.samples = measuring ? 1 : PassTarget::kSamples;
	d.vertexBuffers = info.buffers;
	d.vertexAttributes = info.attributes;
	d.override = &state;
	return effect->renderPipeline(*passes[id].rec, d);
}

SceneRenderer::Impl::Pipelines SceneRenderer::Impl::pipelines(wgpu::TextureFormat format)
{
	Pipelines p;
	p.line = pipeline(Line, int(BlendMode::Alpha), false, format);
	p.meshOpaque = pipeline(Mesh, -1, true, format);
	p.body = pipeline(Body, -1, true, format);
	for (int b = 0; b < fx::kBlendModeCount; ++b) {
		const bool dw = writesDepth(BlendMode(b));
		p.mesh[size_t(b)] = pipeline(Mesh, b, dw, format);
		// decals lie on what is there: they never write depth, cutout ones included
		p.decal[size_t(b)] = pipeline(Decal, b, false, format);
		p.particle[size_t(b)] = pipeline(Sprites, b, dw, format);
		p.ribbon[size_t(b)] = pipeline(Ribbons, b, dw, format);
		p.particleMesh[size_t(b)] = pipeline(MeshParticles, b, dw, format);
	}
	p.particleMeshSolid = pipeline(MeshParticles, int(BlendMode::Alpha), true, format);
	return p;
}

bool SceneRenderer::Impl::build(std::string& error)
{
	const wgpu::Device& dev = gpu->device();
	std::string why;
	std::optional<sfx::Package> package =
		sfx::Package::fromMemory(std::as_bytes(std::span(fx_web_sfxpkg, fx_web_sfxpkg_size)), &why);
	if (!package) {
		error = "scene shaders: " + why;
		return false;
	}
	effect.emplace(dev, std::move(*package));
	for (size_t i = 0; i < kPassCount; ++i) {
		passes[i].rec = effect->pass(kPasses[i].technique);
		if (!passes[i].rec) {
			error = std::string("scene shaders: no pass ") + kPasses[i].technique;
			return false;
		}
		if (const sfx::wgpu::PassLayout* l = effect->layout(*passes[i].rec)) passes[i].pushGroup = l->pushGroup;
	}

	wgpu::SamplerDescriptor sd{};
	sd.magFilter = wgpu::FilterMode::Linear;
	sd.minFilter = wgpu::FilterMode::Linear;
	sd.addressModeU = wgpu::AddressMode::Repeat;
	sd.addressModeV = wgpu::AddressMode::Repeat;
	sampler = dev.CreateSampler(&sd);

	fx::ModelImage px;
	px.width = px.height = 1;
	px.rgba = { 255, 255, 255, 255 };
	white = texture(px, false);

	onCanvas = pipelines(gpu->format());
	solid = pipeline(Solid, -1, true, gpu->format());
	fill = pipeline(Fill, -1, false, gpu->format());

	camera = buffer(sizeof(CameraUBO), wgpu::BufferUsage::Uniform, "camera");
	if (effect->error().empty()) return true;
	error = "scene shaders: " + effect->error();
	return false;
}

/// The groups that hold the same for all of a pass's draws.
void SceneRenderer::Impl::makeGroups()
{
	const sfx::wgpu::Resource resources[] = {
		resource("cam", camera),
		resource("joints", joints),
		resource("pc", pushes),
	};
	for (size_t i = 0; i < kPassCount; ++i) {
		const uint32_t count = uint32_t(effect->layout(*passes[i].rec)->groups.size());
		passes[i].groups.assign(count, nullptr);
		for (uint32_t g = 0; g < count; ++g) {
			const bool perDraw = (g == kTextureGroup && kPasses[i].textured) || (g == kDecalMapGroup && i == Decal);
			if (!perDraw) passes[i].groups[g] = effect->bindGroup(*passes[i].rec, g, resources);
		}
	}
	groupsStale = false;
}

/// Sets a pass's own groups. Its push slot comes with usePush().
void SceneRenderer::Impl::usePass(const wgpu::RenderPassEncoder& pass, PassId id) const
{
	const Pass& p = passes[id];
	for (uint32_t g = 0; g < p.groups.size(); ++g)
		if (p.groups[g] && g != p.pushGroup) pass.SetBindGroup(g, p.groups[g]);
}

void SceneRenderer::Impl::usePush(const wgpu::RenderPassEncoder& pass, PassId id, uint32_t offset) const
{
	const Pass& p = passes[id];
	if (p.pushGroup != sfx::kNone) pass.SetBindGroup(p.pushGroup, p.groups[p.pushGroup], 1, &offset);
}

std::unique_ptr<SceneRenderer::Impl::Texture> SceneRenderer::Impl::texture(const fx::ModelImage& img, bool srgb)
{
	if (img.width <= 0 || img.height <= 0 || img.rgba.size() < size_t(img.width) * size_t(img.height) * 4) return nullptr;
	auto t = std::make_unique<Texture>();
	const uint32_t w = uint32_t(img.width), h = uint32_t(img.height);
	wgpu::TextureDescriptor td{};
	td.size = { w, h, 1 };
	td.format = srgb ? wgpu::TextureFormat::RGBA8UnormSrgb : wgpu::TextureFormat::RGBA8Unorm;
	td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
	t->tex = gpu->device().CreateTexture(&td);
	wgpu::TexelCopyTextureInfo dst{};
	dst.texture = t->tex;
	wgpu::TexelCopyBufferLayout layoutInfo{};
	layoutInfo.bytesPerRow = w * 4;
	layoutInfo.rowsPerImage = h;
	const wgpu::Extent3D extent{ w, h, 1 };
	gpu->queue().WriteTexture(&dst, img.rgba.data(), size_t(w) * h * 4, &layoutInfo, &extent);

	// made for one pass, and good for them all: their layouts of it are the same
	const sfx::wgpu::Resource resources[] = {
		resource("baseTex", t->tex.CreateView()),
		resource("pictureSampler", sampler),
	};
	t->group = effect->bindGroup(*passes[Mesh].rec, kTextureGroup, resources);
	return t;
}

SceneRenderer::Impl::Texture* SceneRenderer::Impl::particleTexture(const std::string& name, fx::AssetCache& assets)
{
	auto it = particleTextures.find(name);
	if (it == particleTextures.end()) {
		std::shared_ptr<const fx::ModelImage> img = assets.texture(name);
		it = particleTextures.emplace(name, img ? texture(*img, false) : nullptr).first;
	}
	return it->second ? it->second.get() : white.get();
}

const wgpu::BindGroup& SceneRenderer::Impl::mapsOf(const fx::DecalDraw& d, fx::AssetCache& assets)
{
	const std::array<std::string, 3> key{ d.reliefMap, d.surfaceMap, d.glowMap };
	const auto it = decalMaps.find(key);
	if (it != decalMaps.end()) return it->second;
	// the shader does not read the white one that stands for a missing map
	auto view = [&](const std::string& name) {
		return (name.empty() ? white.get() : particleTexture(name, assets))->tex.CreateView();
	};
	const sfx::wgpu::Resource resources[] = {
		resource("reliefTex", view(key[0])),
		resource("surfaceTex", view(key[1])),
		resource("glowTex", view(key[2])),
	};
	return decalMaps.emplace(key, effect->bindGroup(*passes[Decal].rec, kDecalMapGroup, resources)).first->second;
}

SceneRenderer::Impl::Model* SceneRenderer::Impl::model(const std::shared_ptr<const fx::Model>& m)
{
	auto it = models.find(m.get());
	if (it != models.end() && !it->second->source.expired()) return it->second.get();
	if (m->vertices.empty() || m->indices.empty()) return nullptr;
	auto g = std::make_unique<Model>();
	g->source = m;
	const size_t vb = m->vertices.size() * sizeof(fx::ModelVertex), ib = m->indices.size() * sizeof(uint32_t);
	g->vertices = buffer(vb, wgpu::BufferUsage::Vertex, "model vertices");
	g->indices = buffer(ib, wgpu::BufferUsage::Index, "model indices");
	gpu->queue().WriteBuffer(g->vertices, 0, m->vertices.data(), vb);
	gpu->queue().WriteBuffer(g->indices, 0, m->indices.data(), ib);
	for (const fx::ModelImage& img : m->images) g->images.push_back(texture(img, true));
	Model* raw = g.get();
	models[m.get()] = std::move(g);
	return raw;
}

const wgpu::RenderPipeline& SceneRenderer::Impl::pipelineFor(const SceneDraw& d) const
{
	switch (d.shader) {
	case SceneDraw::Shader::Body: return use->body;
	case SceneDraw::Shader::Mesh: return d.blend < 0 ? use->meshOpaque : use->mesh[size_t(d.blend)];
	case SceneDraw::Shader::Decal: return use->decal[size_t(d.blend)];
	case SceneDraw::Shader::Sprites: return use->particle[size_t(d.blend)];
	case SceneDraw::Shader::Ribbons: return use->ribbon[size_t(d.blend)];
	case SceneDraw::Shader::MeshParticles:
		return d.depthWrite && BlendMode(d.blend) == BlendMode::Alpha ? use->particleMeshSolid : use->particleMesh[size_t(d.blend)];
	}
	return use->meshOpaque;
}

SceneRenderer::SceneRenderer() : m_impl(std::make_unique<Impl>()) {}
SceneRenderer::~SceneRenderer() = default;

bool SceneRenderer::init(Gpu& gpu, std::string& error)
{
	if (!gpu.device()) {
		error = "no WebGPU device";
		return false;
	}
	m_impl->gpu = &gpu;
	return m_impl->build(error);
}

void SceneRenderer::prepare(const SceneFrame& asked)
{
	Impl& r = *m_impl;
	SceneFrame frame = asked;
	const fx::RenderList& list = *frame.list;
	fx::AssetCache& assets = *frame.assets;
	const wgpu::Queue& queue = r.gpu->queue();
	r.draws.clear();
	r.pushData.clear();
	m_drawCalls = 0;
	r.frameSize = { frame.width, frame.height };
	r.inRect = frame.hasRect();
	r.corner = r.inRect ? glm::min(glm::uvec2(glm::max(glm::ivec2(frame.rect), 0)), r.frameSize) : glm::uvec2(0);
	r.size = r.frameSize - r.corner;
	if (r.inRect) r.size = glm::min(r.size, glm::uvec2(frame.rect.z, frame.rect.w));
	const bool room = r.size.x && r.size.y;
	r.glowing = room && frame.glow.on() && r.glow.ready(*r.gpu, r.size);
	if (!r.glowing) frame.glow = {};
	if (r.glowing && !r.onFloats) {
		r.onFloats = r.pipelines(GlowRenderer::kFormat);
		r.floor = r.pipeline(Floor, kKeepHigher, false, GlowRenderer::kFormat);
	}
	r.use = r.glowing ? &*r.onFloats : &r.onCanvas;

	if (assets.generation() != r.assetGeneration) {
		r.particleTextures.clear();
		r.decalMaps.clear();
		r.assetGeneration = assets.generation();
	}
	for (auto it = r.models.begin(); it != r.models.end();)
		it = it->second->source.expired() ? r.models.erase(it) : std::next(it);

	ScenePlan& plan = r.plan;
	r.planner.plan(frame, plan, true);
	queue.WriteBuffer(r.camera, 0, &plan.camera, sizeof(plan.camera));

	const size_t jointBytes = std::max<size_t>(list.joints.size(), 1) * sizeof(glm::mat4);
	if (!r.joints || r.jointsCapacity < jointBytes) {
		r.ensure(r.joints, r.jointsCapacity, jointBytes, wgpu::BufferUsage::Storage, "joints");
		r.groupsStale = true;
	}
	if (!list.joints.empty()) queue.WriteBuffer(r.joints, 0, list.joints.data(), list.joints.size() * sizeof(glm::mat4));

	// the plan's draws with this device's pipelines, buffers and textures
	std::map<const fx::Model*, Impl::Model*> resolved;
	for (const std::shared_ptr<const fx::Model>& m : plan.models) resolved[m.get()] = r.model(m);
	r.pushData.resize((plan.pushes.size() + 1) * kPushStride, 0);
	for (size_t i = 0; i < plan.pushes.size(); ++i)
		std::memcpy(r.pushData.data() + i * kPushStride, plan.pushes[i].data(), sizeof(PushBlock));
	r.fillPush = uint32_t(plan.pushes.size()) * kPushStride;
	const glm::vec4 fillColor(frame.background, 1.f);
	std::memcpy(r.pushData.data() + r.fillPush, &fillColor, sizeof(fillColor));
	r.lineDrawIndex = r.surfaceDrawIndex = SIZE_MAX;
	for (size_t i = 0; i < plan.draws.size(); ++i) {
		const SceneDraw& s = plan.draws[i];
		if (i == plan.lineDrawIndex) r.lineDrawIndex = r.draws.size();
		if (i == plan.surfaceDrawIndex) r.surfaceDrawIndex = r.draws.size();
		Impl::Draw d{};
		d.pipeline = r.pipelineFor(s);
		d.pass = PassId(s.shader);
		d.push = s.push * kPushStride;
		d.maps = nullptr;
		d.first = s.first;
		d.count = s.count;
		d.baseVertex = s.baseVertex;
		d.firstInstance = s.firstInstance;
		d.instances = s.instances;
		d.hidesLiquid = hidesLiquid(s);
		d.subtracts = s.blend == int(BlendMode::Subtract);
		if (s.shader == SceneDraw::Shader::Sprites || s.shader == SceneDraw::Shader::Ribbons) {
			d.model = nullptr;
			d.texture = &r.particleTexture(*s.texture, assets)->group;
		} else {
			d.model = resolved[s.model];
			if (!d.model) continue;
			if (s.shader == SceneDraw::Shader::Decal) {
				d.texture = &r.particleTexture(*s.texture, assets)->group;
				d.maps = &r.mapsOf(*s.decal, assets);
				d.firstInstance = s.decalBlock;
				r.draws.push_back(d);
				continue;
			}
			d.texture = &r.white->group;
			if (s.image >= 0 && s.image < int(d.model->images.size()) && d.model->images[size_t(s.image)])
				d.texture = &d.model->images[size_t(s.image)]->group;
		}
		r.draws.push_back(d);
	}
	r.lineDrawIndex = std::min(r.lineDrawIndex, r.draws.size());
	r.surfaceDrawIndex = std::min(r.surfaceDrawIndex, r.draws.size());

	const std::vector<ParticleInstance>& inst = plan.instances;
	const size_t instBytes = std::max<size_t>(inst.size(), 1) * sizeof(ParticleInstance);
	r.ensure(r.instances, r.instancesCapacity, instBytes, wgpu::BufferUsage::Vertex, "particles");
	if (!inst.empty()) queue.WriteBuffer(r.instances, 0, inst.data(), inst.size() * sizeof(ParticleInstance));

	if (!plan.decals.empty()) {
		const size_t bytes = plan.decals.size() * sizeof(DecalBlock);
		r.ensure(r.decals, r.decalsCapacity, bytes, wgpu::BufferUsage::Vertex, "decals");
		queue.WriteBuffer(r.decals, 0, plan.decals.data(), bytes);
	}

	// lines
	r.lineCount = frame.lines ? uint32_t(frame.lines->size()) : 0;
	if (r.lineCount) {
		const size_t bytes = r.lineCount * sizeof(fx::LineVertex);
		r.ensure(r.lines, r.linesCapacity, bytes, wgpu::BufferUsage::Vertex, "lines");
		// WriteBuffer wants a multiple of 4 bytes; a LineVertex is 28
		queue.WriteBuffer(r.lines, 0, frame.lines->data(), bytes);
	}

	// push slots, and the passes' bind groups over them
	if (!r.pushes || r.pushesCapacity < r.pushData.size()) {
		r.ensure(r.pushes, r.pushesCapacity, r.pushData.size(), wgpu::BufferUsage::Uniform, "push slots");
		r.groupsStale = true;
	}
	queue.WriteBuffer(r.pushes, 0, r.pushData.data(), r.pushData.size());
	if (r.groupsStale) r.makeGroups();
	if (!r.glowing) {
		if (!plan.surface.empty() && room) r.measureLiquid(r.gpu->frame(), r.corner);
		return;
	}
	// the whole scene in a picture of its own: record() has only to show it
	r.floats.resize(r.gpu->device(), GlowRenderer::kFormat, r.size);
	const wgpu::CommandEncoder encoder = r.gpu->device().CreateCommandEncoder();
	r.floats.begin(encoder, r.glow.scene(), frame.background);
	if (!plan.surface.empty()) r.measureLiquid(r.floats, glm::uvec2(0));
	m_drawCalls = r.drawScene(r.floats, {});
	r.floats.end();
	r.glow.spread(encoder, frame.glow, r.corner);
	const wgpu::CommandBuffer commands = encoder.Finish();
	queue.Submit(1, &commands);
}

/// `at`: the scene's corner in the target.
void SceneRenderer::Impl::measureLiquid(PassTarget& target, glm::uvec2 at)
{
	target.keepBackdrop();
	fluid.measure(*gpu, plan, at, size, target.size(), instances, [&](const wgpu::RenderPassEncoder& pass) {
		pass.SetPipeline(solid);
		usePass(pass, Solid);
		for (const Draw& d : draws) {
			if (!d.hidesLiquid) continue;
			usePush(pass, Solid, d.push);
			pass.SetBindGroup(kTextureGroup, *d.texture);
			pass.SetVertexBuffer(0, d.model->vertices);
			pass.SetIndexBuffer(d.model->indices, wgpu::IndexFormat::Uint32);
			pass.DrawIndexed(d.count, d.instances, d.first, d.baseVertex, d.firstInstance);
		}
	});
}

void SceneRenderer::Impl::enterRect(const wgpu::RenderPassEncoder& pass) const
{
	pass.SetViewport(float(corner.x), float(corner.y), float(size.x), float(size.y), 0.f, 1.f);
	pass.SetScissorRect(corner.x, corner.y, size.x, size.y);
}

void SceneRenderer::Impl::leaveRect(const wgpu::RenderPassEncoder& pass) const
{
	pass.SetViewport(0.f, 0.f, float(frameSize.x), float(frameSize.y), 0.f, 1.f);
	pass.SetScissorRect(0, 0, frameSize.x, frameSize.y);
}

void SceneRenderer::record()
{
	Impl& r = *m_impl;
	if (r.groupsStale || !r.size.x || !r.size.y) return;
	PassTarget& frame = r.gpu->frame();
	// a viewport rect: draw only there, over the background, then give the
	// rest of the pass back whole
	if (r.inRect) r.enterRect(frame.pass());
	if (r.glowing) {
		r.glow.draw(frame.pass());
	} else {
		if (r.inRect) {
			const wgpu::RenderPassEncoder& pass = frame.pass();
			pass.SetPipeline(r.fill);
			r.usePass(pass, Fill);
			r.usePush(pass, Fill, r.fillPush);
			pass.Draw(3);
		}
		m_drawCalls = r.drawScene(frame, [&](const wgpu::RenderPassEncoder& pass) {
			if (r.inRect) r.enterRect(pass);
		});
	}
	if (r.inRect) r.leaveRect(frame.pass());
}

size_t SceneRenderer::Impl::drawScene(PassTarget& target, const std::function<void(const wgpu::RenderPassEncoder&)>& again)
{
	// another one behind the same reference after takeBackdrop()
	const wgpu::RenderPassEncoder& pass = target.pass();
	size_t drawCalls = 0;
	// what is bound, so that a draw sets only what differs
	struct Bound {
		WGPURenderPipeline pipeline = nullptr;
		PassId pass = kPassCount;
		const Model* model = nullptr;
		const wgpu::BindGroup* texture = nullptr;
		const wgpu::Buffer* perInstance = nullptr;	///< the second vertex buffer
		uint32_t push = UINT32_MAX;
	} bound;

	// A target of floats keeps what a subtract draw takes below 0, where the
	// canvas stops: raise that before the next draw of another kind.
	bool belowZero = false;
	auto keepAboveZero = [&](bool subtracts) {
		if (belowZero && !subtracts) {
			pass.SetPipeline(floor);
			pass.Draw(3);
			++drawCalls;
			bound = {};
		}
		belowZero = glowing && subtracts;
	};
	auto drawLines = [&] {
		if (!lineCount) return;
		keepAboveZero(false);
		pass.SetPipeline(use->line);
		usePass(pass, Line);
		pass.SetVertexBuffer(0, lines, 0, lineCount * sizeof(fx::LineVertex));
		pass.Draw(lineCount);
		++drawCalls;
		bound = {};
	};
	auto drawSurface = [&] {
		if (plan.surface.empty()) return;
		keepAboveZero(false);
		target.takeBackdrop();
		if (again) again(pass);
		fluid.draw(target);
		++drawCalls;
		bound = {};
	};

	for (size_t i = 0; i < draws.size(); ++i) {
		if (i == lineDrawIndex) drawLines();
		if (i == surfaceDrawIndex) drawSurface();
		const Draw& d = draws[i];
		if (!d.instances) continue;
		keepAboveZero(d.subtracts);
		if (bound.pipeline != d.pipeline.Get()) {
			pass.SetPipeline(d.pipeline);
			bound.pipeline = d.pipeline.Get();
		}
		if (bound.pass != d.pass) {
			usePass(pass, d.pass);
			bound.pass = d.pass;
			bound.push = UINT32_MAX;	// each pass has a group of its own over the slots
		}
		if (bound.push != d.push) {
			usePush(pass, d.pass, d.push);
			bound.push = d.push;
		}
		if (bound.texture != d.texture) {
			pass.SetBindGroup(kTextureGroup, *d.texture);
			bound.texture = d.texture;
		}
		if (d.maps) pass.SetBindGroup(kDecalMapGroup, *d.maps);
		if (d.pass == Sprites || d.pass == Ribbons) {
			pass.SetVertexBuffer(0, instances);
			bound.model = nullptr;
			if (d.pass == Ribbons) {
				pass.SetVertexBuffer(1, instances, sizeof(ParticleInstance));
				bound.perInstance = nullptr;
			}
			pass.Draw(6, d.instances, 0, d.firstInstance);
			++drawCalls;
			continue;
		}
		if (bound.model != d.model) {
			pass.SetVertexBuffer(0, d.model->vertices);
			pass.SetIndexBuffer(d.model->indices, wgpu::IndexFormat::Uint32);
			bound.model = d.model;
		}
		const wgpu::Buffer* perInstance = d.pass == MeshParticles ? &instances : d.pass == Decal ? &decals : nullptr;
		if (perInstance && bound.perInstance != perInstance) {
			pass.SetVertexBuffer(1, *perInstance);
			bound.perInstance = perInstance;
		}
		pass.DrawIndexed(d.count, d.instances, d.first, d.baseVertex, d.firstInstance);
		++drawCalls;
	}
	if (lineDrawIndex >= draws.size()) drawLines();
	if (surfaceDrawIndex >= draws.size()) drawSurface();
	keepAboveZero(false);
	return drawCalls;
}

} // namespace fx::web
