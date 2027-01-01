#include "fluid_renderer.h"

#include "fluid_web_sfxpkg.h"

#include <sfx/wgpu.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

namespace fx::web {

namespace {

namespace fluid = fx::fluid;

constexpr wgpu::TextureFormat kMapFormat = wgpu::TextureFormat::RG32Float;
constexpr wgpu::TextureFormat kTileFormat = wgpu::TextureFormat::R8Unorm;
/// A push block's slot, bound with a dynamic offset.
constexpr uint32_t kPushStride = 256;
/// The groups of fluid.slang's passes: what they read, and their push block.
constexpr uint32_t kReadGroup = 0, kPushGroup = 1;

const sfx::wgpu::VertexBuffer kBallBuffers[] = { { sizeof(ParticleInstance), wgpu::VertexStepMode::Instance } };
const sfx::wgpu::VertexAttribute kBallAttributes[] = {
	{ "PARTICLE", 0, 0, offsetof(ParticleInstance, posSize), wgpu::VertexFormat::Float32x4 },
	{ "PARTICLE", 1, 0, offsetof(ParticleInstance, color), wgpu::VertexFormat::Float32x4 },
	{ "PARTICLE", 2, 0, offsetof(ParticleInstance, velRot), wgpu::VertexFormat::Float32x4 },
	{ "PARTICLE", 3, 0, offsetof(ParticleInstance, extra), wgpu::VertexFormat::Float32x4 },
};

} // namespace

struct FluidRenderer::Impl {
	struct Target {
		wgpu::Texture tex;
		wgpu::TextureView view;
	};
	struct Pass {
		const sfx::PassRec* rec = nullptr;
		wgpu::RenderPipeline pipeline;
		wgpu::BindGroup read[2];	///< over the first and the second of each pair
		wgpu::BindGroup push;		///< null if it reads no push block
	};

	Gpu* gpu = nullptr;	///< set with the pipelines, by the first liquid
	bool failed = false;
	std::optional<sfx::wgpu::Effect> effect;
	Pass tiles, thickness, depth, smooth, soften, surface;
	wgpu::RenderPipeline surfaceHdr;	///< the surface's in a picture of floats, made when one comes
	wgpu::Sampler sampler;
	wgpu::Buffer frame, pushes;
	size_t pushCapacity = 0;

	glm::uvec2 size{ 0 };
	fluid::Tiles grid;
	Target map[2], color[2], look[2], solid, tileMap;
	wgpu::TextureView backdropView;	///< what the surface's group was made for
	std::vector<uint8_t> pushData;

	bool build(Gpu& g);
	Pass pass(const char* name, std::span<const wgpu::TextureFormat> targets, bool withDepth, uint32_t samples = 1,
		const sfx::StateOverride* state = nullptr);
	/// What `p` reads, from the `i`th of each pair.
	wgpu::BindGroup readGroup(const Pass& p, int i);
	void createTargets(glm::uvec2 wanted);
	uint32_t push(const fluid::Push& p);
	void uploadPushes();
};

FluidRenderer::Impl::Pass FluidRenderer::Impl::pass(const char* name, std::span<const wgpu::TextureFormat> targets,
	bool withDepth, uint32_t samples, const sfx::StateOverride* state)
{
	Pass p;
	p.rec = effect->pass(name);
	if (!p.rec) return p;
	sfx::wgpu::PipelineDesc d;
	d.colorFormats = targets;
	d.depthFormat = withDepth ? PassTarget::kDepthFormat : wgpu::TextureFormat::Undefined;
	d.samples = samples;
	d.vertexBuffers = kBallBuffers;
	d.vertexAttributes = kBallAttributes;
	d.override = state;
	p.pipeline = effect->renderPipeline(*p.rec, d);
	return p;
}

bool FluidRenderer::Impl::build(Gpu& g)
{
	gpu = &g;
	const wgpu::Device& dev = g.device();
	auto fail = [&](const std::string& why) {
		std::fprintf(stderr, "fluid shaders: %s\n", why.c_str());
		failed = true;
		return false;
	};
	std::string why;
	std::optional<sfx::Package> package =
		sfx::Package::fromMemory(std::as_bytes(std::span(fluid_web_sfxpkg, fluid_web_sfxpkg_size)), &why);
	if (!package) return fail(why);
	effect.emplace(dev, std::move(*package));
	// read texel by texel, and neither 32-bit floats nor depth can be filtered
	for (const char* map : { "depthMap", "colorSum", "lookSum", "nearest", "tileMap" })
		effect->setSampleType(map, wgpu::TextureSampleType::UnfilterableFloat);

	const wgpu::TextureFormat sums[kSumTargets] = { kSumFormat, kSumFormat };
	const wgpu::TextureFormat canvas = g.format();
	// the sums add up as they are, as FluidSurface's do
	sfx::StateOverride adding;
	sfx::BlendTarget add;
	add.enable = 1;
	add.srcColor = add.dstColor = add.srcAlpha = add.dstAlpha = sfx::BlendFactor::One;
	for (uint32_t i = 0; i < kSumTargets; ++i) adding.targets[i] = add;
	tiles = pass("tiles", { &kTileFormat, 1 }, false);
	thickness = pass("thickness", sums, true, 1, &adding);
	depth = pass("depth", { &kMapFormat, 1 }, true);
	smooth = pass("smooth", { &kMapFormat, 1 }, false);
	soften = pass("soften", sums, false);
	surface = pass("surface", { &canvas, 1 }, true, PassTarget::kSamples);
	for (const Pass* p : { &tiles, &thickness, &depth, &smooth, &soften, &surface })
		if (!p->pipeline) return fail(p->rec ? effect->error() : "a pass is missing");

	wgpu::SamplerDescriptor sd{};	// clamps to the edge unless told otherwise
	sd.magFilter = wgpu::FilterMode::Linear;
	sd.minFilter = wgpu::FilterMode::Linear;
	sampler = dev.CreateSampler(&sd);

	wgpu::BufferDescriptor bd{};
	bd.label = "fluid frame";
	bd.size = sizeof(FluidUBO);
	bd.usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst;
	frame = dev.CreateBuffer(&bd);
	return true;
}

wgpu::BindGroup FluidRenderer::Impl::readGroup(const Pass& p, int i)
{
	const sfx::wgpu::Resource resources[] = {
		resource("frame", frame),
		resource("depthMap", map[i].view),
		resource("colorSum", color[i].view),
		resource("lookSum", look[i].view),
		resource("nearest", solid.view),
		resource("tileMap", tileMap.view),
		resource("backdrop", backdropView),
		resource("backdropSampler", sampler),
	};
	return effect->bindGroup(*p.rec, kReadGroup, resources);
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
	target(solid, "fluid depth", PassTarget::kDepthFormat, size.x, size.y);
	target(tileMap, "fluid tiles", kTileFormat, grid.across, grid.down);

	// the balls read no target, but have the frame in the same group
	for (Pass* p : { &tiles, &thickness, &depth }) p->read[0] = readGroup(*p, 0);
	for (int i = 0; i < 2; ++i) {
		smooth.read[i] = readGroup(smooth, i);
		soften.read[i] = readGroup(soften, i);
	}
	backdropView = nullptr;	// the surface's is made with the backdrop, in draw()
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
		const sfx::wgpu::Resource resources[] = { resource("pc", pushes) };
		for (Pass* p : { &tiles, &thickness, &depth, &smooth, &soften })
			p->push = effect->bindGroup(*p->rec, kPushGroup, resources);
	}
	gpu->queue().WriteBuffer(pushes, 0, pushData.data(), pushData.size());
}

FluidRenderer::FluidRenderer() : m_impl(std::make_unique<Impl>()) {}
FluidRenderer::~FluidRenderer() = default;

void FluidRenderer::measure(Gpu& gpu, const ScenePlan& plan, glm::uvec2 corner, glm::uvec2 size, glm::uvec2 frame,
	const wgpu::Buffer& instances, const std::function<void(const wgpu::RenderPassEncoder&)>& solids)
{
	Impl& r = *m_impl;
	if (r.failed || (!r.gpu && !r.build(gpu))) return;
	r.createTargets(size);
	const FluidUBO ubo = plan.fluidUniforms(size, corner, frame, false);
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
	auto drawBalls = [&](const wgpu::RenderPassEncoder& pass, const Impl::Pass& p) {
		pass.SetPipeline(p.pipeline);
		pass.SetBindGroup(kReadGroup, p.read[0]);
		pass.SetVertexBuffer(0, instances);
		for (size_t i = 0; i < plan.surface.size(); ++i) {
			const uint32_t slot = uint32_t(i) * kPushStride;
			pass.SetBindGroup(kPushGroup, p.push, 1, &slot);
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
	auto drawRows = [&](const Impl::Pass& p, size_t i, uint32_t slot) {
		pass.SetPipeline(p.pipeline);
		pass.SetBindGroup(kReadGroup, p.read[i % 2]);
		pass.SetBindGroup(kPushGroup, p.push, 1, &slot);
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

void FluidRenderer::draw(PassTarget& target)
{
	Impl& r = *m_impl;
	if (!r.gpu || r.failed) return;
	if (!r.backdropView || r.backdropView.Get() != target.backdrop().Get()) {
		r.backdropView = target.backdrop();
		r.surface.read[0] = r.readGroup(r.surface, 0);
	}
	const wgpu::TextureFormat format = target.format();
	const bool hdr = format != r.gpu->format();
	if (hdr && !r.surfaceHdr) r.surfaceHdr = r.pass("surface", { &format, 1 }, true, PassTarget::kSamples).pipeline;
	const wgpu::RenderPassEncoder& pass = target.pass();
	pass.SetPipeline(hdr ? r.surfaceHdr : r.surface.pipeline);
	pass.SetBindGroup(kReadGroup, r.surface.read[0]);	// it reads no push
	pass.Draw(6 * r.grid.down);
}

} // namespace fx::web
