#include "glow_renderer.h"

#include "glow_web_sfxpkg.h"

#include <render/glow_levels.h>
#include <sfx/wgpu.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>

namespace fx::web {

namespace {

namespace glow = fx::glow;

/// A push block's slot, bound with a dynamic offset.
constexpr uint32_t kPushStride = 256;
static_assert(sizeof(glow::Push) <= kPushStride);
/// The groups of glow.slang's passes: what they read, and their push block.
constexpr uint32_t kReadGroup = 0, kPushGroup = 1;
/// The slots: composite, then a level's way down and its way up.
constexpr uint32_t kSlots = 1 + 2 * glow::kMaxLevels;
constexpr uint32_t downSlot(int level) { return 1 + uint32_t(level); }
constexpr uint32_t upSlot(int level) { return 1 + glow::kMaxLevels + uint32_t(level); }

} // namespace

struct GlowRenderer::Impl {
	struct Pass {
		const sfx::PassRec* rec = nullptr;
		wgpu::RenderPipeline pipeline;
		wgpu::BindGroup push;
	};

	Gpu* gpu = nullptr;	///< set with the pipelines, by the first glow
	bool failed = false;
	std::optional<sfx::wgpu::Effect> effect;
	Pass bright, down, up, composite;
	wgpu::Sampler sampler;
	wgpu::Buffer pushes;

	glm::uvec2 size{ 0 };
	int levels = 0;
	wgpu::TextureView scene;
	std::array<wgpu::TextureView, glow::kMaxLevels> level;
	// what a step reads: the scene, or the level before it on its way
	wgpu::BindGroup readScene, readBoth;
	std::array<wgpu::BindGroup, glow::kMaxLevels> readDown, readUp;	///< by the level read

	bool build(Gpu& g);
	wgpu::BindGroup readGroup(const Pass& p, const wgpu::TextureView& image);
	void resize(glm::uvec2 wanted);
	void draw(const wgpu::RenderPassEncoder& pass, const Pass& p, const wgpu::BindGroup& read, uint32_t slot);
};

bool GlowRenderer::Impl::build(Gpu& g)
{
	gpu = &g;
	auto fail = [&](const std::string& why) {
		std::fprintf(stderr, "glow shaders: %s\n", why.c_str());
		failed = true;
		return false;
	};
	std::string why;
	std::optional<sfx::Package> package =
		sfx::Package::fromMemory(std::as_bytes(std::span(glow_web_sfxpkg, glow_web_sfxpkg_size)), &why);
	if (!package) return fail(why);
	const wgpu::Device& dev = g.device();
	effect.emplace(dev, std::move(*package));

	wgpu::SamplerDescriptor sd{};	// clamps to the edge unless told otherwise
	sd.magFilter = wgpu::FilterMode::Linear;
	sd.minFilter = wgpu::FilterMode::Linear;
	sampler = dev.CreateSampler(&sd);
	wgpu::BufferDescriptor bd{};
	bd.label = "glow pushes";
	bd.size = kSlots * kPushStride;
	bd.usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst;
	pushes = dev.CreateBuffer(&bd);

	const sfx::wgpu::Resource resources[] = { resource("pc", pushes) };
	auto make = [&](Pass& p, const char* name, const wgpu::TextureFormat& format, bool onCanvas) {
		p.rec = effect->pass(name);
		if (!p.rec) return false;
		sfx::wgpu::PipelineDesc d;
		d.colorFormats = { &format, 1 };
		d.depthFormat = onCanvas ? PassTarget::kDepthFormat : wgpu::TextureFormat::Undefined;
		d.samples = onCanvas ? PassTarget::kSamples : 1;
		p.pipeline = effect->renderPipeline(*p.rec, d);
		p.push = effect->bindGroup(*p.rec, kPushGroup, resources);
		return p.pipeline != nullptr;
	};
	const wgpu::TextureFormat canvas = g.format();
	if (make(bright, "bright", kFormat, false) && make(down, "down", kFormat, false) && make(up, "up", kFormat, false)
		&& make(composite, "composite", canvas, true))
		return true;
	return fail(effect->error().empty() ? "a pass is missing" : effect->error());
}

wgpu::BindGroup GlowRenderer::Impl::readGroup(const Pass& p, const wgpu::TextureView& image)
{
	const sfx::wgpu::Resource resources[] = {
		resource("image", image),
		resource("glow", level[0]),
		resource("smoothSampler", sampler),
	};
	return effect->bindGroup(*p.rec, kReadGroup, resources);
}

void GlowRenderer::Impl::resize(glm::uvec2 wanted)
{
	if (wanted == size) return;
	size = wanted;
	auto target = [&](const char* label, uint32_t w, uint32_t h) {
		wgpu::TextureDescriptor td{};
		td.label = label;
		td.size = { w, h, 1 };
		td.format = kFormat;
		td.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding;
		return gpu->device().CreateTexture(&td).CreateView();
	};
	const glow::Levels l = glow::levelsFor(size.x, size.y, 0.f);	// the sizes are the same for any radius
	levels = l.count;
	scene = target("glow scene", size.x, size.y);
	for (int i = 0; i < levels; ++i) level[size_t(i)] = target("glow level", l.level[size_t(i)].width, l.level[size_t(i)].height);
	readScene = readGroup(bright, scene);
	readBoth = readGroup(composite, scene);
	for (int i = 0; i < levels; ++i) {
		readDown[size_t(i)] = readGroup(down, level[size_t(i)]);
		readUp[size_t(i)] = readGroup(up, level[size_t(i)]);
	}
}

void GlowRenderer::Impl::draw(const wgpu::RenderPassEncoder& pass, const Pass& p, const wgpu::BindGroup& read, uint32_t slot)
{
	const uint32_t offset = slot * kPushStride;
	pass.SetPipeline(p.pipeline);
	pass.SetBindGroup(kReadGroup, read);
	pass.SetBindGroup(kPushGroup, p.push, 1, &offset);
	pass.Draw(3);
}

GlowRenderer::GlowRenderer() : m_impl(std::make_unique<Impl>()) {}
GlowRenderer::~GlowRenderer() = default;

bool GlowRenderer::ready(Gpu& gpu, glm::uvec2 size)
{
	Impl& r = *m_impl;
	if (r.failed || (!r.gpu && !r.build(gpu))) return false;
	r.resize(size);
	return true;
}

const wgpu::TextureView& GlowRenderer::scene() const
{
	return m_impl->scene;
}

void GlowRenderer::spread(const wgpu::CommandEncoder& encoder, const fx::Glow& glow, glm::uvec2 corner)
{
	Impl& r = *m_impl;
	const glow::Levels levels = glow::levelsFor(r.size.x, r.size.y, glow.radius);
	std::array<uint8_t, kSlots * kPushStride> data{};
	auto put = [&](uint32_t slot, const glow::Push& p) { std::memcpy(data.data() + slot * kPushStride, &p, sizeof(p)); };
	put(0, glow::compositePush({ corner, r.size }, glow));
	put(downSlot(0), glow::brightPush(levels, glow));
	for (int i = 1; i < r.levels; ++i) put(downSlot(i), glow::downPush(levels, i));
	for (int i = 0; i + 1 < r.levels; ++i) put(upSlot(i), glow::upPush(levels, i));
	r.gpu->queue().WriteBuffer(r.pushes, 0, data.data(), data.size());

	auto step = [&](int to, bool onto, const Impl::Pass& p, const wgpu::BindGroup& read, uint32_t slot) {
		wgpu::RenderPassColorAttachment color{};
		color.view = r.level[size_t(to)];
		color.loadOp = onto ? wgpu::LoadOp::Load : wgpu::LoadOp::Clear;
		color.storeOp = wgpu::StoreOp::Store;
		wgpu::RenderPassDescriptor d{};
		d.colorAttachmentCount = 1;
		d.colorAttachments = &color;
		const wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&d);
		r.draw(pass, p, read, slot);
		pass.End();
	};
	step(0, false, r.bright, r.readScene, downSlot(0));
	for (int i = 1; i < r.levels; ++i) step(i, false, r.down, r.readDown[size_t(i - 1)], downSlot(i));
	for (int i = r.levels - 2; i >= 0; --i) step(i, true, r.up, r.readUp[size_t(i + 1)], upSlot(i));
}

void GlowRenderer::draw(const wgpu::RenderPassEncoder& pass)
{
	Impl& r = *m_impl;
	r.draw(pass, r.composite, r.readBoth, 0);
}

} // namespace fx::web
