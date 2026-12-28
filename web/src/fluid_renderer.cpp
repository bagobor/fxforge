#include "fluid_renderer.h"

#include "fluid_shaders.h"

#include <array>
#include <cstring>
#include <span>
#include <vector>

namespace fx::web {

namespace {

namespace fluid = fx::fluid;

constexpr wgpu::TextureFormat kMapFormat = wgpu::TextureFormat::RG32Float;
constexpr wgpu::TextureFormat kTileFormat = wgpu::TextureFormat::R8Unorm;
/// A push block's slot, bound with a dynamic offset.
constexpr uint32_t kPushStride = 256;

} // namespace

struct FluidRenderer::Impl {
	struct Target {
		wgpu::Texture tex;
		wgpu::TextureView view;
	};
	enum Blend { Opaque, Add, Premultiplied };

	Gpu* gpu = nullptr;	///< set with the pipelines, by the first liquid
	wgpu::ShaderModule module;
	wgpu::BindGroupLayout frameLayout, readLayout, backdropLayout;
	wgpu::PipelineLayout ballLayout, screenLayout, surfaceLayout;
	wgpu::RenderPipeline tiles, thickness, depth, smooth, soften, surface;
	wgpu::Sampler sampler;
	wgpu::Buffer frame, pushes;
	size_t pushCapacity = 0;
	wgpu::BindGroup frameGroup;

	glm::uvec2 size{ 0 };
	fluid::Tiles grid;
	Target map[2], color[2], look[2], solid, tileMap;
	wgpu::BindGroup read[2];	///< over the first and the second of each pair
	wgpu::BindGroup backdropGroup;
	wgpu::TextureView backdropView;	///< what backdropGroup was made for
	std::vector<uint8_t> pushData;

	void build(Gpu& g);
	wgpu::RenderPipeline pipeline(const char* label, const wgpu::PipelineLayout& layout, const char* vs, const char* fs,
		std::span<const wgpu::TextureFormat> targets, Blend blend, bool balls, bool depthTest, bool depthWrite, uint32_t samples = 1);
	void createTargets(glm::uvec2 wanted);
	uint32_t push(const fluid::Push& p);
	void uploadPushes();
};

wgpu::RenderPipeline FluidRenderer::Impl::pipeline(const char* label, const wgpu::PipelineLayout& layout, const char* vs,
	const char* fs, std::span<const wgpu::TextureFormat> targets, Blend blend, bool balls, bool depthTest, bool depthWrite,
	uint32_t samples)
{
	const std::array<wgpu::VertexAttribute, 4> attrs{ {
		{ nullptr, wgpu::VertexFormat::Float32x4, offsetof(ParticleInstance, posSize), 0 },
		{ nullptr, wgpu::VertexFormat::Float32x4, offsetof(ParticleInstance, color), 1 },
		{ nullptr, wgpu::VertexFormat::Float32x4, offsetof(ParticleInstance, velRot), 2 },
		{ nullptr, wgpu::VertexFormat::Float32x4, offsetof(ParticleInstance, extra), 3 },
	} };
	const wgpu::VertexBufferLayout instance{ nullptr, wgpu::VertexStepMode::Instance, sizeof(ParticleInstance), attrs.size(),
		attrs.data() };
	wgpu::BlendState bs{};
	const wgpu::BlendFactor under = blend == Add ? wgpu::BlendFactor::One : wgpu::BlendFactor::OneMinusSrcAlpha;
	bs.color = { wgpu::BlendOperation::Add, wgpu::BlendFactor::One, under };
	bs.alpha = bs.color;
	std::array<wgpu::ColorTargetState, kSumTargets> states{};
	for (size_t i = 0; i < targets.size(); ++i) {
		states[i].format = targets[i];
		states[i].blend = blend == Opaque ? nullptr : &bs;
	}
	wgpu::FragmentState fragment{};
	fragment.module = module;
	fragment.entryPoint = fs;
	fragment.targetCount = targets.size();
	fragment.targets = states.data();
	wgpu::DepthStencilState ds{};
	ds.format = Gpu::kDepthFormat;
	ds.depthWriteEnabled = depthWrite ? wgpu::OptionalBool::True : wgpu::OptionalBool::False;
	ds.depthCompare = wgpu::CompareFunction::LessEqual;

	wgpu::RenderPipelineDescriptor d{};
	d.label = label;
	d.layout = layout;
	d.vertex.module = module;
	d.vertex.entryPoint = vs;
	d.vertex.bufferCount = balls ? 1 : 0;
	d.vertex.buffers = &instance;
	d.primitive.topology = wgpu::PrimitiveTopology::TriangleList;
	d.primitive.cullMode = wgpu::CullMode::None;
	d.depthStencil = depthTest ? &ds : nullptr;
	d.multisample.count = samples;
	d.fragment = &fragment;
	return gpu->device().CreateRenderPipeline(&d);
}

void FluidRenderer::Impl::build(Gpu& g)
{
	gpu = &g;
	const wgpu::Device& dev = g.device();
	module = shaderModule(dev, "fluid", kFluidWgsl);

	constexpr wgpu::ShaderStage both = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment;
	std::array<wgpu::BindGroupLayoutEntry, 2> fe{};
	for (uint32_t i = 0; i < fe.size(); ++i) {
		fe[i].binding = i;
		fe[i].visibility = both;
		fe[i].buffer.type = wgpu::BufferBindingType::Uniform;
		fe[i].buffer.hasDynamicOffset = i == 1;
		fe[i].buffer.minBindingSize = i == 1 ? sizeof(fluid::Push) : sizeof(FluidUBO);
	}
	// no sampler: every one of these is read texel by texel, and the 32-bit
	// floats could not be filtered
	std::array<wgpu::BindGroupLayoutEntry, 5> re{};
	for (uint32_t i = 0; i < re.size(); ++i) {
		re[i].binding = i;
		re[i].visibility = i == 4 ? wgpu::ShaderStage::Vertex : wgpu::ShaderStage::Fragment;
		re[i].texture.sampleType = i == 3 ? wgpu::TextureSampleType::Depth : wgpu::TextureSampleType::UnfilterableFloat;
		re[i].texture.viewDimension = wgpu::TextureViewDimension::e2D;
	}
	std::array<wgpu::BindGroupLayoutEntry, 2> be{};
	be[0].binding = 0;
	be[0].visibility = wgpu::ShaderStage::Fragment;
	be[0].texture.sampleType = wgpu::TextureSampleType::Float;
	be[0].texture.viewDimension = wgpu::TextureViewDimension::e2D;
	be[1].binding = 1;
	be[1].visibility = wgpu::ShaderStage::Fragment;
	be[1].sampler.type = wgpu::SamplerBindingType::Filtering;
	auto groupLayout = [&](std::span<const wgpu::BindGroupLayoutEntry> entries) {
		wgpu::BindGroupLayoutDescriptor d{};
		d.entryCount = entries.size();
		d.entries = entries.data();
		return dev.CreateBindGroupLayout(&d);
	};
	frameLayout = groupLayout(fe);
	readLayout = groupLayout(re);
	backdropLayout = groupLayout(be);
	const wgpu::BindGroupLayout layouts[3] = { frameLayout, readLayout, backdropLayout };
	auto pipelineLayout = [&](size_t groups) {
		wgpu::PipelineLayoutDescriptor d{};
		d.bindGroupLayoutCount = groups;
		d.bindGroupLayouts = layouts;
		return dev.CreatePipelineLayout(&d);
	};
	ballLayout = pipelineLayout(1);
	screenLayout = pipelineLayout(2);
	surfaceLayout = pipelineLayout(3);

	const wgpu::TextureFormat sums[kSumTargets] = { kSumFormat, kSumFormat };
	const wgpu::TextureFormat canvas = g.format();
	tiles = pipeline("fluid tiles", ballLayout, "tileVS", "tileFS", { &kTileFormat, 1 }, Opaque, true, false, false);
	thickness = pipeline("fluid thickness", ballLayout, "ballVS", "thicknessFS", sums, Add, true, true, false);
	depth = pipeline("fluid depth", ballLayout, "ballVS", "depthFS", { &kMapFormat, 1 }, Opaque, true, true, true);
	smooth = pipeline("fluid smooth", screenLayout, "screenVS", "smoothFS", { &kMapFormat, 1 }, Opaque, false, false, false);
	soften = pipeline("fluid soften", screenLayout, "screenVS", "softenFS", sums, Opaque, false, false, false);
	surface = pipeline("fluid surface", surfaceLayout, "screenVS", "surfaceFS", { &canvas, 1 }, Premultiplied, false, true, false,
		Gpu::kSamples);

	wgpu::SamplerDescriptor sd{};	// clamps to the edge unless told otherwise
	sd.magFilter = wgpu::FilterMode::Linear;
	sd.minFilter = wgpu::FilterMode::Linear;
	sampler = dev.CreateSampler(&sd);

	wgpu::BufferDescriptor bd{};
	bd.label = "fluid frame";
	bd.size = sizeof(FluidUBO);
	bd.usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst;
	frame = dev.CreateBuffer(&bd);
}

void FluidRenderer::Impl::createTargets(glm::uvec2 wanted)
{
	if (wanted == size) return;
	size = wanted;
	grid = fluid::tilesFor(size.x, size.y);
	const wgpu::Device& dev = gpu->device();
	auto target = [&](Target& t, const char* label, wgpu::TextureFormat format, uint32_t w, uint32_t h) {
		wgpu::TextureDescriptor td{};
		td.label = label;
		td.size = { w, h, 1 };
		td.format = format;
		td.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding;
		t.tex = dev.CreateTexture(&td);
		t.view = t.tex.CreateView();
	};
	for (int i = 0; i < 2; ++i) {
		target(map[i], "fluid map", kMapFormat, size.x, size.y);
		target(color[i], "fluid colour", kSumFormat, size.x, size.y);
		target(look[i], "fluid look", kSumFormat, size.x, size.y);
	}
	target(solid, "fluid depth", Gpu::kDepthFormat, size.x, size.y);
	target(tileMap, "fluid tiles", kTileFormat, grid.across, grid.down);

	for (int i = 0; i < 2; ++i) {
		const wgpu::TextureView views[5] = { map[i].view, color[i].view, look[i].view, solid.view, tileMap.view };
		std::array<wgpu::BindGroupEntry, 5> e{};
		for (uint32_t b = 0; b < e.size(); ++b) {
			e[b].binding = b;
			e[b].textureView = views[b];
		}
		wgpu::BindGroupDescriptor d{};
		d.layout = readLayout;
		d.entryCount = e.size();
		d.entries = e.data();
		read[i] = dev.CreateBindGroup(&d);
	}
}

/// Keeps a push block for this frame; its offset for SetBindGroup.
uint32_t FluidRenderer::Impl::push(const fluid::Push& p)
{
	const size_t at = pushData.size();
	pushData.resize(at + kPushStride, 0);
	std::memcpy(pushData.data() + at, &p, sizeof(p));
	return uint32_t(at);
}

void FluidRenderer::Impl::uploadPushes()
{
	if (!pushes || pushCapacity < pushData.size()) {
		pushCapacity = pushData.size();
		wgpu::BufferDescriptor bd{};
		bd.label = "fluid pushes";
		bd.size = pushCapacity;
		bd.usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst;
		pushes = gpu->device().CreateBuffer(&bd);
		std::array<wgpu::BindGroupEntry, 2> e{};
		e[0].binding = 0;
		e[0].buffer = frame;
		e[0].size = sizeof(FluidUBO);
		e[1].binding = 1;
		e[1].buffer = pushes;
		e[1].size = sizeof(fluid::Push);
		wgpu::BindGroupDescriptor d{};
		d.layout = frameLayout;
		d.entryCount = e.size();
		d.entries = e.data();
		frameGroup = gpu->device().CreateBindGroup(&d);
	}
	gpu->queue().WriteBuffer(pushes, 0, pushData.data(), pushData.size());
}

FluidRenderer::FluidRenderer() : m_impl(std::make_unique<Impl>()) {}
FluidRenderer::~FluidRenderer() = default;

void FluidRenderer::measure(Gpu& gpu, const ScenePlan& plan, glm::uvec2 corner, glm::uvec2 size, const wgpu::Buffer& instances,
	const std::function<void(const wgpu::RenderPassEncoder&)>& solids)
{
	Impl& r = *m_impl;
	if (!r.gpu) r.build(gpu);
	r.createTargets(size);
	const FluidUBO ubo = plan.fluidUniforms(size, corner, { gpu.width(), gpu.height() }, false);
	gpu.queue().WriteBuffer(r.frame, 0, &ubo, sizeof(ubo));

	r.pushData.clear();
	for (const SurfaceBalls& b : plan.surface) r.push(fluid::ballPush(b.tint, b.stretch, b.emissive));
	const auto smooth = fluid::smoothPushes(fluid::blurWidth(plan.surface));
	const auto soften = fluid::softenPushes();
	const uint32_t firstSmooth = uint32_t(r.pushData.size());
	for (const fluid::Push& p : smooth) r.push(p);
	const uint32_t firstSoften = uint32_t(r.pushData.size());
	for (const fluid::Push& p : soften) r.push(p);
	r.uploadPushes();

	const wgpu::CommandEncoder encoder = gpu.device().CreateCommandEncoder();
	// the attachments start empty or as they are; the depth buffer goes with the balls
	auto begin = [&](std::initializer_list<const Impl::Target*> targets, bool clear, bool withDepth, bool clearDepth) {
		std::array<wgpu::RenderPassColorAttachment, kSumTargets> color{};
		size_t n = 0;
		for (const Impl::Target* t : targets) {
			color[n].view = t->view;
			color[n].loadOp = clear ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
			color[n].storeOp = wgpu::StoreOp::Store;
			color[n++].clearValue = { 0.0, 0.0, 0.0, 0.0 };
		}
		wgpu::RenderPassDepthStencilAttachment depth{};
		depth.view = r.solid.view;
		depth.depthLoadOp = clearDepth ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
		depth.depthStoreOp = wgpu::StoreOp::Store;
		depth.depthClearValue = 1.f;
		wgpu::RenderPassDescriptor d{};
		d.colorAttachmentCount = n;
		d.colorAttachments = color.data();
		d.depthStencilAttachment = withDepth ? &depth : nullptr;
		return encoder.BeginRenderPass(&d);
	};
	auto drawBalls = [&](const wgpu::RenderPassEncoder& pass, const wgpu::RenderPipeline& p) {
		pass.SetPipeline(p);
		pass.SetVertexBuffer(0, instances);
		for (size_t i = 0; i < plan.surface.size(); ++i) {
			const uint32_t slot = uint32_t(i) * kPushStride;
			pass.SetBindGroup(0, r.frameGroup, 1, &slot);
			pass.Draw(6, plan.surface[i].count, 0, plan.surface[i].first);
		}
	};
	wgpu::RenderPassEncoder pass = begin({ &r.tileMap }, true, false, false);
	drawBalls(pass, r.tiles);
	pass.End();
	pass = begin({ &r.color[0], &r.look[0] }, true, true, true);
	solids(pass);
	drawBalls(pass, r.thickness);
	pass.End();
	pass = begin({ &r.map[0] }, true, true, false);
	drawBalls(pass, r.depth);
	pass.End();

	// The rows leave the rest of a target as it is, and it has to be empty:
	// the second of a pair is cleared when it is first drawn to.
	auto drawRows = [&](const wgpu::RenderPipeline& p, size_t i, uint32_t slot) {
		pass.SetPipeline(p);
		pass.SetBindGroup(0, r.frameGroup, 1, &slot);
		pass.SetBindGroup(1, r.read[i % 2]);
		pass.Draw(6 * r.grid.down);
		pass.End();
	};
	for (size_t i = 0; i < smooth.size(); ++i) {
		pass = begin({ &r.map[1 - i % 2] }, i == 0, false, false);
		drawRows(r.smooth, i, firstSmooth + uint32_t(i) * kPushStride);
	}
	for (size_t i = 0; i < soften.size(); ++i) {
		pass = begin({ &r.color[1 - i % 2], &r.look[1 - i % 2] }, i == 0, false, false);
		drawRows(r.soften, i, firstSoften + uint32_t(i) * kPushStride);
	}
	const wgpu::CommandBuffer commands = encoder.Finish();
	gpu.queue().Submit(1, &commands);
}

void FluidRenderer::draw(const wgpu::RenderPassEncoder& pass)
{
	Impl& r = *m_impl;
	if (!r.gpu || !r.read[0]) return;
	if (!r.backdropGroup || r.backdropView.Get() != r.gpu->backdrop().Get()) {
		r.backdropView = r.gpu->backdrop();
		std::array<wgpu::BindGroupEntry, 2> e{};
		e[0].binding = 0;
		e[0].textureView = r.backdropView;
		e[1].binding = 1;
		e[1].sampler = r.sampler;
		wgpu::BindGroupDescriptor d{};
		d.layout = r.backdropLayout;
		d.entryCount = e.size();
		d.entries = e.data();
		r.backdropGroup = r.gpu->device().CreateBindGroup(&d);
	}
	const uint32_t slot = 0;	// it reads no push
	pass.SetPipeline(r.surface);
	pass.SetBindGroup(0, r.frameGroup, 1, &slot);
	pass.SetBindGroup(1, r.read[0]);
	pass.SetBindGroup(2, r.backdropGroup);
	pass.Draw(6 * r.grid.down);
}

} // namespace fx::web
