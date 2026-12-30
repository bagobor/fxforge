#include "scene_renderer.h"

#include "fluid_renderer.h"
#include "scene_shaders.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace fx::web {

namespace {

using fx::BlendMode;

/// A draw's push block lives in its own slot of one uniform buffer, bound
/// with a dynamic offset: WebGPU has no push constants.
constexpr uint32_t kPushStride = 256;
constexpr uint32_t kPushSize = sizeof(PushBlock) + sizeof(DecalBlock);	///< the shader's Push
static_assert(kPushSize <= kPushStride);

bool writesDepth(BlendMode blend)
{
	return blend == BlendMode::Cutout;
}

/// Colour blending for -1 (opaque) or a BlendMode, as Renderer3D's blendTarget().
wgpu::BlendState blendState(int blend, bool& enabled)
{
	using F = wgpu::BlendFactor;
	wgpu::BlendState b{};
	b.color = { wgpu::BlendOperation::Add, F::One, F::Zero };
	b.alpha = { wgpu::BlendOperation::Add, F::One, F::OneMinusSrcAlpha };
	enabled = blend >= 0 && BlendMode(blend) != BlendMode::Cutout;
	if (!enabled) return b;
	switch (BlendMode(blend)) {
	case BlendMode::Alpha:
		b.color = { wgpu::BlendOperation::Add, F::SrcAlpha, F::OneMinusSrcAlpha };
		break;
	case BlendMode::Additive:
		b.color = { wgpu::BlendOperation::Add, F::SrcAlpha, F::One };
		b.alpha.dstFactor = F::One;
		break;
	case BlendMode::Premultiplied:
		b.color = { wgpu::BlendOperation::Add, F::One, F::OneMinusSrcAlpha };
		break;
	case BlendMode::Multiply:
		b.color = { wgpu::BlendOperation::Add, F::Dst, F::Zero };
		b.alpha = { wgpu::BlendOperation::Add, F::Zero, F::One };
		break;
	case BlendMode::Screen:
		b.color = { wgpu::BlendOperation::Add, F::One, F::OneMinusSrc };
		break;
	case BlendMode::Subtract:
		b.color = { wgpu::BlendOperation::ReverseSubtract, F::SrcAlpha, F::One };
		b.alpha = { wgpu::BlendOperation::Add, F::Zero, F::One };
		break;
	case BlendMode::Cutout: break;
	}
	return b;
}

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
	enum class Kind : uint8_t { Mesh, Decal, Sprites, MeshParticles };
	/// One draw, worked out in prepare().
	struct Draw {
		wgpu::RenderPipeline pipeline;
		Kind kind;
		Model* model;	///< null for sprites
		const wgpu::BindGroup* texture;
		const wgpu::BindGroup* maps;	///< decals: the surface maps
		uint32_t push;	///< byte offset of its push slot
		uint32_t first, count;	///< index range (meshes), vertices (sprites)
		int32_t baseVertex;
		uint32_t firstInstance, instances;
		bool hidesLiquid;
	};
	Gpu* gpu = nullptr;
	wgpu::ShaderModule module;
	wgpu::BindGroupLayout frameLayout, texLayout, decalMapLayout;
	wgpu::PipelineLayout layout, decalLayout;
	wgpu::RenderPipeline line, meshOpaque, body, particleMeshSolid;
	wgpu::RenderPipeline solid;	///< a mesh's depth, in FluidRenderer's measuring pass
	std::array<wgpu::RenderPipeline, fx::kBlendModeCount> meshPipe, decalPipe, particlePipe, particleMeshPipe;
	wgpu::Sampler sampler;
	std::unique_ptr<Texture> white;

	wgpu::Buffer camera, joints, pushes, instances, lines;
	size_t jointsCapacity = 0, pushesCapacity = 0, instancesCapacity = 0, linesCapacity = 0;
	wgpu::BindGroup frameGroup;
	bool frameGroupStale = true;

	std::map<std::string, std::unique_ptr<Texture>> particleTextures;	///< and decals'
	std::map<std::array<std::string, 3>, wgpu::BindGroup> decalMaps;	///< by the names of the maps
	std::map<const fx::Model*, std::unique_ptr<Model>> models;
	uint64_t assetGeneration = 0;
	ScenePlanner planner;
	FluidRenderer fluid;

	// the editor's viewport: a rect of the pass, filled with the background
	wgpu::RenderPipeline fill;
	wgpu::Buffer fillColor;
	wgpu::BindGroup fillGroup;
	bool inRect = false;
	glm::uvec2 corner{ 0 }, size{ 0 };	///< the scene's part of the pass
	glm::uvec2 passSize{ 0 };

	// this frame
	ScenePlan plan;
	std::vector<Draw> draws;
	std::vector<uint8_t> pushData;
	uint32_t lineCount = 0;
	size_t lineDrawIndex = 0;	///< lines go in after the body meshes
	size_t surfaceDrawIndex = 0;	///< the liquid goes in before draws[surfaceDrawIndex]

	void build();
	wgpu::RenderPipeline pipeline(const char* label, Kind kind, const char* vs, const char* fs, int blend, bool depthWrite,
		bool lineList = false, bool measuring = false);
	wgpu::Buffer buffer(size_t bytes, wgpu::BufferUsage usage, const char* label);
	void ensure(wgpu::Buffer& buf, size_t& capacity, size_t bytes, wgpu::BufferUsage usage, const char* label);
	std::unique_ptr<Texture> texture(const fx::ModelImage& img, bool srgb);
	Texture* particleTexture(const std::string& name, fx::AssetCache& assets);
	const wgpu::BindGroup& mapsOf(const fx::DecalDraw& d, fx::AssetCache& assets);
	Model* model(const std::shared_ptr<const fx::Model>& m);
	const wgpu::RenderPipeline& pipelineFor(const SceneDraw& d) const;
	void measureLiquid();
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

wgpu::RenderPipeline SceneRenderer::Impl::pipeline(const char* label, Kind kind, const char* vs, const char* fs, int blend,
	bool depthWrite, bool lineList, bool measuring)
{
	// vertex layouts, as Renderer3D's
	const std::array<wgpu::VertexAttribute, 2> lineAttrs{ {
		{ nullptr, wgpu::VertexFormat::Float32x3, offsetof(fx::LineVertex, pos), 0 },
		{ nullptr, wgpu::VertexFormat::Float32x4, offsetof(fx::LineVertex, color), 1 },
	} };
	const std::array<wgpu::VertexAttribute, 5> meshAttrs{ {
		{ nullptr, wgpu::VertexFormat::Float32x3, offsetof(fx::ModelVertex, pos), 0 },
		{ nullptr, wgpu::VertexFormat::Float32x3, offsetof(fx::ModelVertex, normal), 1 },
		{ nullptr, wgpu::VertexFormat::Float32x2, offsetof(fx::ModelVertex, uv), 2 },
		{ nullptr, wgpu::VertexFormat::Uint16x4, offsetof(fx::ModelVertex, joints), 3 },
		{ nullptr, wgpu::VertexFormat::Float32x4, offsetof(fx::ModelVertex, weights), 4 },
	} };
	auto instanceAttrs = [](uint32_t loc) {
		return std::array<wgpu::VertexAttribute, 4>{ {
			{ nullptr, wgpu::VertexFormat::Float32x4, offsetof(ParticleInstance, posSize), loc },
			{ nullptr, wgpu::VertexFormat::Float32x4, offsetof(ParticleInstance, color), loc + 1 },
			{ nullptr, wgpu::VertexFormat::Float32x4, offsetof(ParticleInstance, velRot), loc + 2 },
			{ nullptr, wgpu::VertexFormat::Float32x4, offsetof(ParticleInstance, extra), loc + 3 },
		} };
	};
	const auto spriteAttrs = instanceAttrs(0);
	const auto meshInstanceAttrs = instanceAttrs(3);

	std::array<wgpu::VertexBufferLayout, 2> buffers{};
	uint32_t bufferCount = 1;
	if (lineList) {
		buffers[0] = { nullptr, wgpu::VertexStepMode::Vertex, sizeof(fx::LineVertex), lineAttrs.size(), lineAttrs.data() };
	} else if (kind == Kind::Sprites) {
		buffers[0] = { nullptr, wgpu::VertexStepMode::Instance, sizeof(ParticleInstance), spriteAttrs.size(), spriteAttrs.data() };
	} else if (kind == Kind::MeshParticles) {
		// the particle shader reads position, normal and uv only
		buffers[0] = { nullptr, wgpu::VertexStepMode::Vertex, sizeof(fx::ModelVertex), 3, meshAttrs.data() };
		buffers[1] = { nullptr, wgpu::VertexStepMode::Instance, sizeof(ParticleInstance), meshInstanceAttrs.size(),
			meshInstanceAttrs.data() };
		bufferCount = 2;
	} else {
		buffers[0] = { nullptr, wgpu::VertexStepMode::Vertex, sizeof(fx::ModelVertex), meshAttrs.size(), meshAttrs.data() };
	}

	bool blending = false;
	const wgpu::BlendState bs = blendState(blend, blending);
	std::array<wgpu::ColorTargetState, FluidRenderer::kSumTargets> targets{};
	targets[0].format = gpu->format();
	targets[0].blend = blending ? &bs : nullptr;
	if (measuring)
		for (wgpu::ColorTargetState& t : targets) {
			t.format = FluidRenderer::kSumFormat;
			t.writeMask = wgpu::ColorWriteMask::None;
		}
	wgpu::FragmentState fragment{};
	fragment.module = module;
	fragment.entryPoint = fs;
	fragment.targetCount = measuring ? targets.size() : 1;
	fragment.targets = targets.data();
	wgpu::DepthStencilState ds{};
	ds.format = Gpu::kDepthFormat;
	ds.depthWriteEnabled = depthWrite ? wgpu::OptionalBool::True : wgpu::OptionalBool::False;
	ds.depthCompare = wgpu::CompareFunction::LessEqual;

	wgpu::RenderPipelineDescriptor d{};
	d.label = label;
	d.layout = kind == Kind::Decal ? decalLayout : layout;
	d.vertex.module = module;
	d.vertex.entryPoint = vs;
	d.vertex.bufferCount = bufferCount;
	d.vertex.buffers = buffers.data();
	d.primitive.topology = lineList ? wgpu::PrimitiveTopology::LineList : wgpu::PrimitiveTopology::TriangleList;
	d.primitive.cullMode = wgpu::CullMode::None;
	d.depthStencil = &ds;
	d.multisample.count = measuring ? 1 : Gpu::kSamples;
	d.fragment = &fragment;
	return gpu->device().CreateRenderPipeline(&d);
}

void SceneRenderer::Impl::build()
{
	const wgpu::Device& dev = gpu->device();
	module = shaderModule(dev, "scene", kSceneWgsl);
	std::array<wgpu::BindGroupLayoutEntry, 3> fe{};
	fe[0].binding = 0;
	fe[0].visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment;
	fe[0].buffer.type = wgpu::BufferBindingType::Uniform;
	fe[0].buffer.minBindingSize = sizeof(CameraUBO);
	fe[1].binding = 1;
	fe[1].visibility = wgpu::ShaderStage::Vertex;
	fe[1].buffer.type = wgpu::BufferBindingType::ReadOnlyStorage;
	fe[2].binding = 2;
	fe[2].visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment;
	fe[2].buffer.type = wgpu::BufferBindingType::Uniform;
	fe[2].buffer.hasDynamicOffset = true;
	fe[2].buffer.minBindingSize = kPushSize;
	wgpu::BindGroupLayoutDescriptor fd{};
	fd.entryCount = fe.size();
	fd.entries = fe.data();
	frameLayout = dev.CreateBindGroupLayout(&fd);

	std::array<wgpu::BindGroupLayoutEntry, 2> te{};
	te[0].binding = 0;
	te[0].visibility = wgpu::ShaderStage::Fragment;
	te[0].texture.sampleType = wgpu::TextureSampleType::Float;
	te[0].texture.viewDimension = wgpu::TextureViewDimension::e2D;
	te[1].binding = 1;
	te[1].visibility = wgpu::ShaderStage::Fragment;
	te[1].sampler.type = wgpu::SamplerBindingType::Filtering;
	wgpu::BindGroupLayoutDescriptor td{};
	td.entryCount = te.size();
	td.entries = te.data();
	texLayout = dev.CreateBindGroupLayout(&td);

	std::array<wgpu::BindGroupLayoutEntry, 3> me{};
	for (uint32_t i = 0; i < me.size(); ++i) {
		me[i] = te[0];
		me[i].binding = i;
	}
	td.entryCount = me.size();
	td.entries = me.data();
	decalMapLayout = dev.CreateBindGroupLayout(&td);

	const wgpu::BindGroupLayout layouts[3] = { frameLayout, texLayout, decalMapLayout };
	wgpu::PipelineLayoutDescriptor pld{};
	pld.bindGroupLayoutCount = 2;
	pld.bindGroupLayouts = layouts;
	layout = dev.CreatePipelineLayout(&pld);
	pld.bindGroupLayoutCount = 3;
	decalLayout = dev.CreatePipelineLayout(&pld);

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

	// The fill: one triangle over the viewport in one colour, behind
	// everything (depth 1, no depth write).
	static const char* kFillWgsl = R"(
@group(0) @binding(0) var<uniform> color : vec4f;
@vertex fn vs(@builtin(vertex_index) i : u32) -> @builtin(position) vec4f {
	let p = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
	return vec4f(p * 2.0 - 1.0, 1.0, 1.0);
}
@fragment fn fs() -> @location(0) vec4f { return color; }
)";
	const wgpu::ShaderModule fillModule = shaderModule(dev, "fill", kFillWgsl);
	wgpu::ColorTargetState fillTarget{};
	fillTarget.format = gpu->format();
	wgpu::FragmentState fillFragment{};
	fillFragment.module = fillModule;
	fillFragment.entryPoint = "fs";
	fillFragment.targetCount = 1;
	fillFragment.targets = &fillTarget;
	wgpu::DepthStencilState fillDepth{};
	fillDepth.format = Gpu::kDepthFormat;
	fillDepth.depthWriteEnabled = wgpu::OptionalBool::False;
	fillDepth.depthCompare = wgpu::CompareFunction::Always;
	wgpu::RenderPipelineDescriptor fd2{};
	fd2.label = "fill";
	fd2.vertex.module = fillModule;
	fd2.vertex.entryPoint = "vs";
	fd2.primitive.topology = wgpu::PrimitiveTopology::TriangleList;
	fd2.depthStencil = &fillDepth;
	fd2.multisample.count = Gpu::kSamples;
	fd2.fragment = &fillFragment;
	fill = dev.CreateRenderPipeline(&fd2);
	fillColor = buffer(16, wgpu::BufferUsage::Uniform, "fill colour");
	wgpu::BindGroupEntry fe2{};
	fe2.binding = 0;
	fe2.buffer = fillColor;
	fe2.size = 16;
	wgpu::BindGroupDescriptor fgd{};
	fgd.layout = fill.GetBindGroupLayout(0);
	fgd.entryCount = 1;
	fgd.entries = &fe2;
	fillGroup = dev.CreateBindGroup(&fgd);

	line = pipeline("lines", Kind::Mesh, "lineVS", "lineFS", int(BlendMode::Alpha), false, true);
	meshOpaque = pipeline("mesh opaque", Kind::Mesh, "meshVS", "meshFS", -1, true);
	solid = pipeline("solids before the liquid", Kind::Mesh, "meshVS", "solidFS", -1, true, false, true);
	body = pipeline("body", Kind::Mesh, "meshVS", "bodyFS", -1, true);
	for (int b = 0; b < fx::kBlendModeCount; ++b) {
		const bool dw = writesDepth(BlendMode(b));
		meshPipe[size_t(b)] = pipeline("mesh", Kind::Mesh, "meshVS", "meshFS", b, dw);
		// decals lie on what is there: they never write depth, cutout ones included
		decalPipe[size_t(b)] = pipeline("decal", Kind::Decal, "decalVS", "decalFS", b, false);
		particlePipe[size_t(b)] = pipeline("sprites", Kind::Sprites, "particleVS", "particleFS", b, dw);
		particleMeshPipe[size_t(b)] = pipeline("mesh particles", Kind::MeshParticles, "particleMeshVS", "particleMeshFS", b, dw);
	}
	particleMeshSolid = pipeline("solid mesh particles", Kind::MeshParticles, "particleMeshVS", "particleMeshFS",
		int(BlendMode::Alpha), true);

	camera = buffer(sizeof(CameraUBO), wgpu::BufferUsage::Uniform, "camera");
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

	std::array<wgpu::BindGroupEntry, 2> e{};
	e[0].binding = 0;
	e[0].textureView = t->tex.CreateView();
	e[1].binding = 1;
	e[1].sampler = sampler;
	wgpu::BindGroupDescriptor bgd{};
	bgd.layout = texLayout;
	bgd.entryCount = e.size();
	bgd.entries = e.data();
	t->group = gpu->device().CreateBindGroup(&bgd);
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
	std::array<wgpu::BindGroupEntry, 3> e{};
	for (uint32_t i = 0; i < e.size(); ++i) {
		e[i].binding = i;
		e[i].textureView = (key[i].empty() ? white.get() : particleTexture(key[i], assets))->tex.CreateView();
	}
	wgpu::BindGroupDescriptor bgd{};
	bgd.layout = decalMapLayout;
	bgd.entryCount = e.size();
	bgd.entries = e.data();
	return decalMaps.emplace(key, gpu->device().CreateBindGroup(&bgd)).first->second;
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
	case SceneDraw::Shader::Body: return body;
	case SceneDraw::Shader::Mesh: return d.blend < 0 ? meshOpaque : meshPipe[size_t(d.blend)];
	case SceneDraw::Shader::Decal: return decalPipe[size_t(d.blend)];
	case SceneDraw::Shader::Sprites: return particlePipe[size_t(d.blend)];
	case SceneDraw::Shader::MeshParticles:
		return d.depthWrite && BlendMode(d.blend) == BlendMode::Alpha ? particleMeshSolid : particleMeshPipe[size_t(d.blend)];
	}
	return meshOpaque;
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
	m_impl->build();
	return true;
}

void SceneRenderer::prepare(const SceneFrame& frame)
{
	Impl& r = *m_impl;
	const fx::RenderList& list = *frame.list;
	fx::AssetCache& assets = *frame.assets;
	const wgpu::Queue& queue = r.gpu->queue();
	r.draws.clear();
	r.pushData.clear();
	m_drawCalls = 0;
	r.passSize = { frame.width, frame.height };
	r.inRect = frame.hasRect();
	r.corner = r.inRect ? glm::min(glm::uvec2(glm::max(glm::ivec2(frame.rect), 0)), r.passSize) : glm::uvec2(0);
	r.size = r.passSize - r.corner;
	if (r.inRect) r.size = glm::min(r.size, glm::uvec2(frame.rect.z, frame.rect.w));
	if (frame.hasRect()) {
		const glm::vec4 c(frame.background, 1.f);
		queue.WriteBuffer(r.fillColor, 0, &c, sizeof(c));
	}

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
		r.frameGroupStale = true;
	}
	if (!list.joints.empty()) queue.WriteBuffer(r.joints, 0, list.joints.data(), list.joints.size() * sizeof(glm::mat4));

	// the plan's draws with this device's pipelines, buffers and textures
	std::map<const fx::Model*, Impl::Model*> resolved;
	for (const std::shared_ptr<const fx::Model>& m : plan.models) resolved[m.get()] = r.model(m);
	r.pushData.resize(std::max<size_t>(plan.pushes.size(), 1) * kPushStride, 0);
	for (size_t i = 0; i < plan.pushes.size(); ++i)
		std::memcpy(r.pushData.data() + i * kPushStride, plan.pushes[i].data(), sizeof(PushBlock));
	r.lineDrawIndex = r.surfaceDrawIndex = SIZE_MAX;
	for (size_t i = 0; i < plan.draws.size(); ++i) {
		const SceneDraw& s = plan.draws[i];
		if (i == plan.lineDrawIndex) r.lineDrawIndex = r.draws.size();
		if (i == plan.surfaceDrawIndex) r.surfaceDrawIndex = r.draws.size();
		Impl::Draw d{};
		d.pipeline = r.pipelineFor(s);
		d.push = s.push * kPushStride;
		d.maps = nullptr;
		d.first = s.first;
		d.count = s.count;
		d.baseVertex = s.baseVertex;
		d.firstInstance = s.firstInstance;
		d.instances = s.instances;
		d.hidesLiquid = hidesLiquid(s);
		if (s.shader == SceneDraw::Shader::Sprites) {
			d.kind = Impl::Kind::Sprites;
			d.model = nullptr;
			d.texture = &r.particleTexture(*s.texture, assets)->group;
		} else {
			d.kind = s.shader == SceneDraw::Shader::MeshParticles ? Impl::Kind::MeshParticles : Impl::Kind::Mesh;
			d.model = resolved[s.model];
			if (!d.model) continue;
			if (s.shader == SceneDraw::Shader::Decal) {
				d.kind = Impl::Kind::Decal;
				d.texture = &r.particleTexture(*s.texture, assets)->group;
				d.maps = &r.mapsOf(*s.decal, assets);
				// its slot: the mesh's push block, and the decal's own after it
				d.push = uint32_t(r.pushData.size());
				r.pushData.resize(r.pushData.size() + kPushStride, 0);
				std::memcpy(r.pushData.data() + d.push, plan.pushes[s.push].data(), sizeof(PushBlock));
				std::memcpy(r.pushData.data() + d.push + sizeof(PushBlock), &plan.decals[s.decalBlock], sizeof(DecalBlock));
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

	// lines
	r.lineCount = frame.lines ? uint32_t(frame.lines->size()) : 0;
	if (r.lineCount) {
		const size_t bytes = r.lineCount * sizeof(fx::LineVertex);
		r.ensure(r.lines, r.linesCapacity, bytes, wgpu::BufferUsage::Vertex, "lines");
		// WriteBuffer wants a multiple of 4 bytes; a LineVertex is 28
		queue.WriteBuffer(r.lines, 0, frame.lines->data(), bytes);
	}

	// push slots, and the frame's bind group over them
	if (!r.pushes || r.pushesCapacity < r.pushData.size()) {
		r.ensure(r.pushes, r.pushesCapacity, r.pushData.size(), wgpu::BufferUsage::Uniform, "push slots");
		r.frameGroupStale = true;
	}
	queue.WriteBuffer(r.pushes, 0, r.pushData.data(), r.pushData.size());
	if (r.frameGroupStale) {
		std::array<wgpu::BindGroupEntry, 3> e{};
		e[0].binding = 0;
		e[0].buffer = r.camera;
		e[0].size = sizeof(CameraUBO);
		e[1].binding = 1;
		e[1].buffer = r.joints;
		e[1].size = r.jointsCapacity & ~size_t(63);
		e[2].binding = 2;
		e[2].buffer = r.pushes;
		e[2].size = kPushSize;
		wgpu::BindGroupDescriptor bgd{};
		bgd.layout = r.frameLayout;
		bgd.entryCount = e.size();
		bgd.entries = e.data();
		r.frameGroup = r.gpu->device().CreateBindGroup(&bgd);
		r.frameGroupStale = false;
	}
	if (!plan.surface.empty() && r.size.x && r.size.y) r.measureLiquid();
}

void SceneRenderer::Impl::measureLiquid()
{
	gpu->keepBackdrop();
	fluid.measure(*gpu, plan, corner, size, instances, [&](const wgpu::RenderPassEncoder& pass) {
		pass.SetPipeline(solid);
		for (const Draw& d : draws) {
			if (!d.hidesLiquid) continue;
			pass.SetBindGroup(0, frameGroup, 1, &d.push);
			pass.SetBindGroup(1, *d.texture);
			pass.SetVertexBuffer(0, d.model->vertices);
			pass.SetIndexBuffer(d.model->indices, wgpu::IndexFormat::Uint32);
			pass.DrawIndexed(d.count, d.instances, d.first, d.baseVertex, d.firstInstance);
		}
	});
}

void SceneRenderer::record()
{
	Impl& r = *m_impl;
	if (!r.frameGroup || !r.size.x || !r.size.y) return;
	// the frame's pass: another one behind the same reference after takeBackdrop()
	const wgpu::RenderPassEncoder& pass = r.gpu->pass();
	// a viewport rect: draw only there, over the background, then give the
	// rest of the pass back whole
	auto enterRect = [&] {
		pass.SetViewport(float(r.corner.x), float(r.corner.y), float(r.size.x), float(r.size.y), 0.f, 1.f);
		pass.SetScissorRect(r.corner.x, r.corner.y, r.size.x, r.size.y);
	};
	if (r.inRect) {
		enterRect();
		pass.SetPipeline(r.fill);
		pass.SetBindGroup(0, r.fillGroup);
		pass.Draw(3);
	}
	struct Restore {
		const wgpu::RenderPassEncoder& pass;
		glm::uvec2 size;
		bool on;
		~Restore()
		{
			if (!on) return;
			pass.SetViewport(0.f, 0.f, float(size.x), float(size.y), 0.f, 1.f);
			pass.SetScissorRect(0, 0, size.x, size.y);
		}
	} restore{ pass, r.passSize, r.inRect };
	const wgpu::RenderPipeline* bound = nullptr;
	const Impl::Model* boundModel = nullptr;
	const wgpu::BindGroup* boundTex = nullptr;
	bool instancesBound = false;
	uint32_t boundPush = UINT32_MAX;

	auto drawLines = [&] {
		if (!r.lineCount) return;
		pass.SetPipeline(r.line);
		pass.SetBindGroup(0, r.frameGroup, 1, &(boundPush = 0));
		pass.SetBindGroup(1, r.white->group);
		pass.SetVertexBuffer(0, r.lines, 0, r.lineCount * sizeof(fx::LineVertex));
		pass.Draw(r.lineCount);
		++m_drawCalls;
		bound = &r.line;
		boundModel = nullptr;
		boundTex = &r.white->group;
		instancesBound = false;
	};
	auto drawSurface = [&] {
		if (r.plan.surface.empty()) return;
		r.gpu->takeBackdrop();
		if (r.inRect) enterRect();
		r.fluid.draw(pass);
		++m_drawCalls;
		bound = nullptr;
		boundModel = nullptr;
		boundTex = nullptr;
		instancesBound = false;
		boundPush = UINT32_MAX;
	};

	for (size_t i = 0; i < r.draws.size(); ++i) {
		if (i == r.lineDrawIndex) drawLines();
		if (i == r.surfaceDrawIndex) drawSurface();
		const Impl::Draw& d = r.draws[i];
		if (!d.instances) continue;
		if (bound != &d.pipeline) {
			pass.SetPipeline(d.pipeline);
			bound = &d.pipeline;
		}
		if (boundPush != d.push) {
			pass.SetBindGroup(0, r.frameGroup, 1, &d.push);
			boundPush = d.push;
		}
		if (boundTex != d.texture) {
			pass.SetBindGroup(1, *d.texture);
			boundTex = d.texture;
		}
		if (d.maps) pass.SetBindGroup(2, *d.maps);
		if (d.kind == Impl::Kind::Sprites) {
			pass.SetVertexBuffer(0, r.instances);
			boundModel = nullptr;
			instancesBound = false;
			pass.Draw(6, d.instances, 0, d.firstInstance);
			++m_drawCalls;
			continue;
		}
		if (boundModel != d.model) {
			pass.SetVertexBuffer(0, d.model->vertices);
			pass.SetIndexBuffer(d.model->indices, wgpu::IndexFormat::Uint32);
			boundModel = d.model;
		}
		if (d.kind == Impl::Kind::MeshParticles && !instancesBound) {
			pass.SetVertexBuffer(1, r.instances);
			instancesBound = true;
		}
		pass.DrawIndexed(d.count, d.instances, d.first, d.baseVertex, d.firstInstance);
		++m_drawCalls;
	}
	if (r.lineDrawIndex >= r.draws.size()) drawLines();
	if (r.surfaceDrawIndex >= r.draws.size()) drawSurface();
}

} // namespace fx::web
