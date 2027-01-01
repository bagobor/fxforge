#include "gui_device.h"

#include <guiplatform/common/image_decode.h>

#include <array>
#include <cstring>

namespace fx::web {

namespace pc = gui::platform_common;

namespace {

// gamegui's gui.vert and gui.frag in WGSL. Positions are GUI units, origin
// top left; colours are packed ARGB words, so the normalised bytes read b, g,
// r, a. Textures are sampled nearest, and a distance field is filtered by
// hand, as the Vulkan device does.
const char* kGuiWgsl = R"(
struct View { size: vec2f, pad: vec2f };
@group(0) @binding(0) var<uniform> view: View;
@group(1) @binding(0) var tex: texture_2d<f32>;
@group(1) @binding(1) var samp: sampler;

struct VOut {
	@builtin(position) pos: vec4f,
	@location(0) color: vec4f,
	@location(1) uv: vec2f,
	@location(2) @interpolate(flat) sdf: vec2f,
};

@vertex fn vs(@location(0) p: vec2f, @location(1) uv: vec2f, @location(2) c: vec4f, @location(3) sdf: vec2f) -> VOut {
	var o: VOut;
	o.pos = vec4f(2.0 * p.x / view.size.x - 1.0, 1.0 - 2.0 * p.y / view.size.y, 0.5, 1.0);
	o.color = c.bgra;
	o.uv = uv;
	o.sdf = sdf;
	return o;
}

fn fieldAt(uv: vec2f) -> f32 {
	let size = vec2i(textureDimensions(tex, 0));
	let p = uv * vec2f(size) - 0.5;
	let f = fract(p);
	let i = vec2i(floor(p));
	let hi = size - 1;
	let a = textureLoad(tex, clamp(i, vec2i(0), hi), 0).a;
	let b = textureLoad(tex, clamp(i + vec2i(1, 0), vec2i(0), hi), 0).a;
	let c = textureLoad(tex, clamp(i + vec2i(0, 1), vec2i(0), hi), 0).a;
	let d = textureLoad(tex, clamp(i + vec2i(1, 1), vec2i(0), hi), 0).a;
	return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

@fragment fn fs(i: VOut) -> @location(0) vec4f {
	let t = textureSample(tex, samp, i.uv);
	if (i.sdf.x > 0.0) {
		let soft = max(i.sdf.y, 1e-5);
		let a = smoothstep(i.sdf.x - soft, i.sdf.x + soft, fieldAt(i.uv));
		return vec4f(i.color.rgb, i.color.a * a);
	}
	return i.color * t;
}
)";

constexpr size_t kChunkQuads = pc::MAX_QUADS_PER_DRAW;
constexpr size_t kChunkBytes = kChunkQuads * pc::VERTICES_PER_QUAD * sizeof(pc::QuadVertex);

} // namespace

class WebTexture : public gui::Texture {
public:
	WebTexture(gui::RenderDevice& owner, GuiDevice::Impl& impl) : Texture(owner), m_impl(impl) {}

	bool init(const void* data, size_t size, unsigned width, unsigned height, PixelFormat format);
	bool upload(const std::vector<uint8_t>& rgba, unsigned width, unsigned height);
	void update(const void* data, size_t size, unsigned width, unsigned height, PixelFormat format) override
	{
		init(data, size, width, height, format);
	}
	void setSource(const std::string& name)
	{
		m_filename = name;
		m_image_format = DF_PNG;
	}
	const wgpu::BindGroup& group() const { return m_group; }

private:
	GuiDevice::Impl& m_impl;
	wgpu::Texture m_texture;
	wgpu::BindGroup m_group;
};

struct GuiDevice::Impl {
	Gpu& gpu;
	wgpu::RenderPipeline alpha, additive;
	wgpu::BindGroupLayout viewLayout, texLayout;
	wgpu::Buffer viewBuffer, indices;
	wgpu::BindGroup viewGroup;
	wgpu::Sampler sampler;

	/// Vertex buffers a frame fills in order; their contents are written at
	/// endFrame(), before the pass that reads them is submitted.
	struct Chunk {
		wgpu::Buffer buffer;
		std::vector<pc::QuadVertex> vertices;
	};
	std::vector<Chunk> chunks;
	size_t chunk = 0;
	bool inFrame = false;
	glm::vec2 viewSize{ 0.f };
	wgpu::RenderPipeline bound;
	const wgpu::BindGroup* boundTex = nullptr;

	explicit Impl(Gpu& g) : gpu(g) {}

	void build()
	{
		const wgpu::Device& dev = gpu.device();
		const wgpu::ShaderModule module = shaderModule(dev, "gui", kGuiWgsl);

		wgpu::BindGroupLayoutEntry ve{};
		ve.binding = 0;
		ve.visibility = wgpu::ShaderStage::Vertex;
		ve.buffer.type = wgpu::BufferBindingType::Uniform;
		wgpu::BindGroupLayoutDescriptor vd{};
		vd.entryCount = 1;
		vd.entries = &ve;
		viewLayout = dev.CreateBindGroupLayout(&vd);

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

		const wgpu::BindGroupLayout layouts[2] = { viewLayout, texLayout };
		wgpu::PipelineLayoutDescriptor pld{};
		pld.bindGroupLayoutCount = 2;
		pld.bindGroupLayouts = layouts;
		const wgpu::PipelineLayout layout = dev.CreatePipelineLayout(&pld);

		const std::array<wgpu::VertexAttribute, 4> attrs{ {
			{ nullptr, wgpu::VertexFormat::Float32x2, offsetof(pc::QuadVertex, x), 0 },
			{ nullptr, wgpu::VertexFormat::Float32x2, offsetof(pc::QuadVertex, u), 1 },
			{ nullptr, wgpu::VertexFormat::Unorm8x4, offsetof(pc::QuadVertex, color), 2 },
			{ nullptr, wgpu::VertexFormat::Float32x2, offsetof(pc::QuadVertex, sdfEdge), 3 },
		} };
		wgpu::VertexBufferLayout vbl{};
		vbl.arrayStride = sizeof(pc::QuadVertex);
		vbl.stepMode = wgpu::VertexStepMode::Vertex;
		vbl.attributeCount = attrs.size();
		vbl.attributes = attrs.data();

		auto make = [&](bool add) {
			wgpu::BlendState blend{};
			blend.color = { wgpu::BlendOperation::Add, wgpu::BlendFactor::SrcAlpha,
				add ? wgpu::BlendFactor::One : wgpu::BlendFactor::OneMinusSrcAlpha };
			blend.alpha = { wgpu::BlendOperation::Add, wgpu::BlendFactor::SrcAlpha,
				add ? wgpu::BlendFactor::One : wgpu::BlendFactor::OneMinusSrcAlpha };
			wgpu::ColorTargetState target{};
			target.format = gpu.format();
			target.blend = &blend;
			wgpu::FragmentState fs{};
			fs.module = module;
			fs.entryPoint = "fs";
			fs.targetCount = 1;
			fs.targets = &target;
			// the GUI goes over the scene: it neither tests nor writes depth
			wgpu::DepthStencilState ds{};
			ds.format = PassTarget::kDepthFormat;
			ds.depthWriteEnabled = wgpu::OptionalBool::False;
			ds.depthCompare = wgpu::CompareFunction::Always;
			wgpu::RenderPipelineDescriptor d{};
			d.label = add ? "gui additive" : "gui alpha";
			d.layout = layout;
			d.vertex.module = module;
			d.vertex.entryPoint = "vs";
			d.vertex.bufferCount = 1;
			d.vertex.buffers = &vbl;
			d.primitive.topology = wgpu::PrimitiveTopology::TriangleList;
			d.primitive.cullMode = wgpu::CullMode::None;
			d.depthStencil = &ds;
			d.multisample.count = PassTarget::kSamples;
			d.fragment = &fs;
			return dev.CreateRenderPipeline(&d);
		};
		alpha = make(false);
		additive = make(true);

		wgpu::BufferDescriptor bd{};
		bd.size = 16;
		bd.usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst;
		viewBuffer = dev.CreateBuffer(&bd);
		wgpu::BindGroupEntry be{};
		be.binding = 0;
		be.buffer = viewBuffer;
		be.size = 16;
		wgpu::BindGroupDescriptor bgd{};
		bgd.layout = viewLayout;
		bgd.entryCount = 1;
		bgd.entries = &be;
		viewGroup = dev.CreateBindGroup(&bgd);

		std::vector<uint16_t> idx(kChunkQuads * pc::INDICES_PER_QUAD);
		pc::fillQuadIndices(idx.data(), kChunkQuads);
		bd.size = idx.size() * sizeof(uint16_t);
		bd.usage = wgpu::BufferUsage::Index | wgpu::BufferUsage::CopyDst;
		indices = dev.CreateBuffer(&bd);
		gpu.queue().WriteBuffer(indices, 0, idx.data(), bd.size);

		wgpu::SamplerDescriptor sd{};
		sd.magFilter = wgpu::FilterMode::Nearest;
		sd.minFilter = wgpu::FilterMode::Nearest;
		sampler = dev.CreateSampler(&sd);
	}

	/// Room for `count` vertices in one chunk; where they go.
	pc::QuadVertex* reserve(size_t count, size_t& chunkIndex, size_t& first)
	{
		if (chunk < chunks.size() && chunks[chunk].vertices.size() + count > kChunkQuads * pc::VERTICES_PER_QUAD) ++chunk;
		if (chunk >= chunks.size()) {
			Chunk c;
			wgpu::BufferDescriptor bd{};
			bd.size = kChunkBytes;
			bd.usage = wgpu::BufferUsage::Vertex | wgpu::BufferUsage::CopyDst;
			c.buffer = gpu.device().CreateBuffer(&bd);
			c.vertices.reserve(kChunkQuads * pc::VERTICES_PER_QUAD);
			chunks.push_back(std::move(c));
		}
		Chunk& c = chunks[chunk];
		chunkIndex = chunk;
		first = c.vertices.size();
		c.vertices.resize(first + count);
		return c.vertices.data() + first;
	}

	void draw(const gui::RenderDevice& owner, bool add, WebTexture* tex, const gui::QuadInfo* quads, size_t count,
		float sx, float sy, float ps)
	{
		const wgpu::RenderPassEncoder& pass = gpu.pass();
		const glm::vec2 size(float(owner.getViewport().w), float(owner.getViewport().h));
		if (size != viewSize) {
			// one viewport a frame in practice; a change mid-frame would need a buffer per draw
			viewSize = size;
			const float data[4] = { size.x, size.y, 0.f, 0.f };
			gpu.queue().WriteBuffer(viewBuffer, 0, data, sizeof(data));
		}
		const wgpu::RenderPipeline& p = add ? additive : alpha;
		if (p.Get() != bound.Get()) {
			pass.SetPipeline(p);
			pass.SetBindGroup(0, viewGroup);
			pass.SetIndexBuffer(indices, wgpu::IndexFormat::Uint16);
			bound = p;
			boundTex = nullptr;
		}
		if (boundTex != &tex->group()) {
			pass.SetBindGroup(1, tex->group());
			boundTex = &tex->group();
		}
		while (count > 0) {
			const size_t n = std::min(count, kChunkQuads);
			size_t ci = 0, first = 0;
			pc::QuadVertex* v = reserve(n * pc::VERTICES_PER_QUAD, ci, first);
			for (size_t i = 0; i < n; ++i) pc::fillQuadVertices(quads[i], v, sx, sy, ps);
			pass.SetVertexBuffer(0, chunks[ci].buffer, first * sizeof(pc::QuadVertex), n * pc::VERTICES_PER_QUAD * sizeof(pc::QuadVertex));
			pass.DrawIndexed(uint32_t(n * pc::INDICES_PER_QUAD));
			quads += n;
			count -= n;
		}
	}
};

bool WebTexture::init(const void* data, size_t size, unsigned width, unsigned height, PixelFormat format)
{
	if (!width || !height) return false;
	std::vector<uint8_t> rgba;
	if (!pc::convertToRGBA8(data, size, width, height, format, rgba)) return false;
	if (!upload(rgba, width, height)) return false;
	m_format = format;
	return true;
}

bool WebTexture::upload(const std::vector<uint8_t>& rgba, unsigned width, unsigned height)
{
	const wgpu::Device& dev = m_impl.gpu.device();
	wgpu::TextureDescriptor td{};
	td.size = { width, height, 1 };
	td.format = wgpu::TextureFormat::RGBA8Unorm;
	td.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
	m_texture = dev.CreateTexture(&td);
	wgpu::TexelCopyTextureInfo dst{};
	dst.texture = m_texture;
	wgpu::TexelCopyBufferLayout layout{};
	layout.bytesPerRow = width * 4;
	layout.rowsPerImage = height;
	const wgpu::Extent3D extent{ width, height, 1 };
	m_impl.gpu.queue().WriteTexture(&dst, rgba.data(), rgba.size(), &layout, &extent);

	std::array<wgpu::BindGroupEntry, 2> e{};
	e[0].binding = 0;
	e[0].textureView = m_texture.CreateView();
	e[1].binding = 1;
	e[1].sampler = m_impl.sampler;
	wgpu::BindGroupDescriptor bgd{};
	bgd.layout = m_impl.texLayout;
	bgd.entryCount = e.size();
	bgd.entries = e.data();
	m_group = dev.CreateBindGroup(&bgd);
	m_size.width = float(width);
	m_size.height = float(height);
	m_format = PF_RGBA8888;
	// a texture already bound in this frame keeps its old group bound
	m_impl.boundTex = nullptr;
	return true;
}

GuiDevice::GuiDevice(gui::filesystem_ptr fs, Gpu& gpu) : m_fs(std::move(fs)), m_impl(std::make_unique<Impl>(gpu))
{
	viewport = { 0, 0, 1024, 768 };
	m_impl->build();
}

GuiDevice::~GuiDevice() = default;

void GuiDevice::beginFrame()
{
	m_impl->inFrame = true;
	m_impl->chunk = 0;
	for (Impl::Chunk& c : m_impl->chunks) c.vertices.clear();
	m_impl->bound = nullptr;
	m_impl->boundTex = nullptr;
	m_impl->viewSize = glm::vec2(0.f);
}

void GuiDevice::endFrame()
{
	for (Impl::Chunk& c : m_impl->chunks)
		if (!c.vertices.empty())
			m_impl->gpu.queue().WriteBuffer(c.buffer, 0, c.vertices.data(), c.vertices.size() * sizeof(pc::QuadVertex));
	m_impl->inFrame = false;
}

gui::TexturePtr GuiDevice::createTexture(const void* data, size_t size, unsigned int width, unsigned int height,
	gui::Texture::PixelFormat format)
{
	auto t = std::make_shared<WebTexture>(*this, *m_impl);
	if (!t->init(data, size, width, height, format)) return nullptr;
	return t;
}

gui::TexturePtr GuiDevice::createTexture(const std::string& filename)
{
	if (!m_fs) return nullptr;
	std::vector<uint8_t> rgba;
	unsigned w = 0, h = 0;
	if (!pc::loadImageFile(*m_fs, filename, rgba, w, h)) return nullptr;
	auto t = std::make_shared<WebTexture>(*this, *m_impl);
	if (!t->upload(rgba, w, h)) return nullptr;
	t->setSource(filename);
	return t;
}

void GuiDevice::renderImmediate(const gui::QuadInfo& q, gui::Texture* texture, bool isAdditive)
{
	if (!m_impl->inFrame || !texture) return;
	m_impl->draw(*this, isAdditive, static_cast<WebTexture*>(texture), &q, 1, 1.f, 1.f, m_pixelScale);
}

void GuiDevice::render(const gui::Batches& batches, const gui::Quads& quads, size_t numBatches, gui::Size scale)
{
	takeFrameVersion();	// every frame is filled anew
	if (!m_impl->inFrame) return;
	for (size_t b = 0; b < numBatches; ++b) {
		const gui::BatchInfo& batch = batches[b];
		if (batch.texture && batch.numQuads)
			m_impl->draw(*this, batch.isAdditiveBlend, static_cast<WebTexture*>(batch.texture), &quads[batch.startQuad],
				batch.numQuads, scale.width, scale.height, m_pixelScale);
		if (batch.callbackInfo.window && batch.callbackInfo.afterRenderCallback) {
			batch.callbackInfo.afterRenderCallback(batch.callbackInfo.window, batch.callbackInfo.dest, batch.callbackInfo.clip);
			m_impl->bound = nullptr;
		}
	}
}

} // namespace fx::web
