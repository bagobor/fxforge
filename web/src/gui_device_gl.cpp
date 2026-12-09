#include "gui_device_gl.h"

#include <guiplatform/common/image_decode.h>

#include <algorithm>
#include <cstddef>
#include <vector>

namespace fx::web {

namespace pc = gui::platform_common;

namespace {

// GuiDevice's WGSL (gamegui's gui.vert and gui.frag) in GLSL ES 3.00.
const char* kGuiVS = R"glsl(#version 300 es
precision highp float;
uniform vec2 viewSize;
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aColor;
layout(location = 3) in vec2 aSdf;
out vec4 vColor;
out vec2 vUv;
flat out vec2 vSdf;

void main() {
	gl_Position = vec4(2.0 * aPos.x / viewSize.x - 1.0, 1.0 - 2.0 * aPos.y / viewSize.y, 0.5, 1.0);
	vColor = aColor.bgra;
	vUv = aUv;
	vSdf = aSdf;
}
)glsl";

const char* kGuiFS = R"glsl(#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
uniform sampler2D tex;
in vec4 vColor;
in vec2 vUv;
flat in vec2 vSdf;
out vec4 fragColor;

float fieldAt(vec2 uv) {
	ivec2 size = textureSize(tex, 0);
	vec2 p = uv * vec2(size) - 0.5;
	vec2 f = fract(p);
	ivec2 i = ivec2(floor(p));
	ivec2 hi = size - 1;
	float a = texelFetch(tex, clamp(i, ivec2(0), hi), 0).a;
	float b = texelFetch(tex, clamp(i + ivec2(1, 0), ivec2(0), hi), 0).a;
	float c = texelFetch(tex, clamp(i + ivec2(0, 1), ivec2(0), hi), 0).a;
	float d = texelFetch(tex, clamp(i + ivec2(1, 1), ivec2(0), hi), 0).a;
	return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

void main() {
	vec4 t = texture(tex, vUv);
	if (vSdf.x > 0.0) {
		float soft = max(vSdf.y, 1e-5);
		float a = smoothstep(vSdf.x - soft, vSdf.x + soft, fieldAt(vUv));
		fragColor = vec4(vColor.rgb, vColor.a * a);
		return;
	}
	fragColor = vColor * t;
}
)glsl";

constexpr size_t kRingVertices = pc::MAX_QUADS_PER_DRAW * pc::VERTICES_PER_QUAD;

const void* offset(size_t bytes)
{
	return reinterpret_cast<const void*>(bytes);
}

} // namespace

class GlTexture : public gui::Texture {
public:
	GlTexture(gui::RenderDevice& owner, GlGuiDevice::Impl& impl) : Texture(owner), m_impl(impl) {}
	~GlTexture() override
	{
		if (m_texture) glDeleteTextures(1, &m_texture);
	}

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
	GLuint id() const { return m_texture; }

private:
	GlGuiDevice::Impl& m_impl;
	GLuint m_texture = 0;
};

struct GlGuiDevice::Impl {
	Gl& gl;
	GLuint program = 0, vao = 0, vertices = 0, indices = 0;
	GLint viewSizeLoc = -1;
	/// Vertices go into one buffer a frame, each draw after the last; a
	/// full buffer starts again in fresh storage.
	size_t cursor = 0;
	std::vector<pc::QuadVertex> scratch;
	bool inFrame = false;
	bool bound = false;
	int boundBlend = -1;	///< 0 alpha, 1 additive
	GLuint boundTex = 0;

	explicit Impl(Gl& g) : gl(g) {}
	~Impl()
	{
		if (program) glDeleteProgram(program);
		if (vao) glDeleteVertexArrays(1, &vao);
		const GLuint b[2] = { vertices, indices };
		glDeleteBuffers(2, b);
	}

	void build()
	{
		program = glProgram("gui", kGuiVS, kGuiFS);
		glUseProgram(program);
		glUniform1i(glGetUniformLocation(program, "tex"), 0);
		viewSizeLoc = glGetUniformLocation(program, "viewSize");
		glUseProgram(0);

		glGenVertexArrays(1, &vao);
		glGenBuffers(1, &vertices);
		glGenBuffers(1, &indices);
		glBindVertexArray(vao);
		for (GLuint a = 0; a < 4; ++a) glEnableVertexAttribArray(a);
		std::vector<uint16_t> idx(pc::MAX_QUADS_PER_DRAW * pc::INDICES_PER_QUAD);
		pc::fillQuadIndices(idx.data(), pc::MAX_QUADS_PER_DRAW);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
		glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(idx.size() * sizeof(uint16_t)), idx.data(), GL_STATIC_DRAW);
		glBindVertexArray(0);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
		glBindBuffer(GL_ARRAY_BUFFER, vertices);
		glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(kRingVertices * sizeof(pc::QuadVertex)), nullptr, GL_STREAM_DRAW);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		scratch.reserve(kRingVertices);
	}

	void draw(const gui::RenderDevice& owner, bool add, GlTexture* tex, const gui::QuadInfo* quads, size_t count, float sx,
		float sy, float ps)
	{
		if (!bound) {
			// the scene left its own state: set all of ours
			glUseProgram(program);
			glUniform2f(viewSizeLoc, float(owner.getViewport().w), float(owner.getViewport().h));
			glBindVertexArray(vao);
			glBindBuffer(GL_ARRAY_BUFFER, vertices);
			glDisable(GL_DEPTH_TEST);
			glDisable(GL_CULL_FACE);
			glEnable(GL_BLEND);
			glBlendEquation(GL_FUNC_ADD);
			glActiveTexture(GL_TEXTURE0);
			bound = true;
			boundBlend = -1;
			boundTex = 0;
		}
		if (boundBlend != int(add)) {
			glBlendFunc(GL_SRC_ALPHA, add ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
			boundBlend = int(add);
		}
		if (boundTex != tex->id()) {
			glBindTexture(GL_TEXTURE_2D, tex->id());
			boundTex = tex->id();
		}
		while (count > 0) {
			const size_t n = std::min(count, size_t(pc::MAX_QUADS_PER_DRAW));
			const size_t vcount = n * pc::VERTICES_PER_QUAD;
			if (cursor + vcount > kRingVertices) {
				glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(kRingVertices * sizeof(pc::QuadVertex)), nullptr, GL_STREAM_DRAW);
				cursor = 0;
			}
			scratch.resize(vcount);
			pc::QuadVertex* v = scratch.data();
			for (size_t i = 0; i < n; ++i) pc::fillQuadVertices(quads[i], v, sx, sy, ps);
			const size_t base = cursor * sizeof(pc::QuadVertex);
			glBufferSubData(GL_ARRAY_BUFFER, GLintptr(base), GLsizeiptr(vcount * sizeof(pc::QuadVertex)), scratch.data());
			const GLsizei stride = sizeof(pc::QuadVertex);
			glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(pc::QuadVertex, x)));
			glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(pc::QuadVertex, u)));
			glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, offset(base + offsetof(pc::QuadVertex, color)));
			glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, offset(base + offsetof(pc::QuadVertex, sdfEdge)));
			glDrawElements(GL_TRIANGLES, GLsizei(n * pc::INDICES_PER_QUAD), GL_UNSIGNED_SHORT, nullptr);
			cursor += vcount;
			quads += n;
			count -= n;
		}
	}
};

bool GlTexture::init(const void* data, size_t size, unsigned width, unsigned height, PixelFormat format)
{
	if (!width || !height) return false;
	std::vector<uint8_t> rgba;
	if (!pc::convertToRGBA8(data, size, width, height, format, rgba)) return false;
	if (!upload(rgba, width, height)) return false;
	m_format = format;
	return true;
}

bool GlTexture::upload(const std::vector<uint8_t>& rgba, unsigned width, unsigned height)
{
	if (!m_texture) glGenTextures(1, &m_texture);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, m_texture);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(width), GLsizei(height), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	m_size.width = float(width);
	m_size.height = float(height);
	m_format = PF_RGBA8888;
	// this unit's binding changed under the device's feet
	m_impl.boundTex = 0;
	return true;
}

GlGuiDevice::GlGuiDevice(gui::filesystem_ptr fs, Gl& gl) : m_fs(std::move(fs)), m_impl(std::make_unique<Impl>(gl))
{
	viewport = { 0, 0, 1024, 768 };
	m_impl->build();
}

GlGuiDevice::~GlGuiDevice() = default;

void GlGuiDevice::beginFrame()
{
	m_impl->inFrame = true;
	m_impl->bound = false;
	// fresh storage each frame, so no draw waits on the last frame's
	glBindBuffer(GL_ARRAY_BUFFER, m_impl->vertices);
	glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(kRingVertices * sizeof(pc::QuadVertex)), nullptr, GL_STREAM_DRAW);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	m_impl->cursor = 0;
}

void GlGuiDevice::endFrame()
{
	m_impl->inFrame = false;
	glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glDisable(GL_BLEND);
}

gui::TexturePtr GlGuiDevice::createTexture(const void* data, size_t size, unsigned int width, unsigned int height,
	gui::Texture::PixelFormat format)
{
	auto t = std::make_shared<GlTexture>(*this, *m_impl);
	if (!t->init(data, size, width, height, format)) return nullptr;
	return t;
}

gui::TexturePtr GlGuiDevice::createTexture(const std::string& filename)
{
	if (!m_fs) return nullptr;
	std::vector<uint8_t> rgba;
	unsigned w = 0, h = 0;
	if (!pc::loadImageFile(*m_fs, filename, rgba, w, h)) return nullptr;
	auto t = std::make_shared<GlTexture>(*this, *m_impl);
	if (!t->upload(rgba, w, h)) return nullptr;
	t->setSource(filename);
	return t;
}

void GlGuiDevice::renderImmediate(const gui::QuadInfo& q, gui::Texture* texture, bool isAdditive)
{
	if (!m_impl->inFrame || !texture) return;
	m_impl->draw(*this, isAdditive, static_cast<GlTexture*>(texture), &q, 1, 1.f, 1.f, m_pixelScale);
}

void GlGuiDevice::render(const gui::Batches& batches, const gui::Quads& quads, size_t numBatches, gui::Size scale)
{
	takeFrameVersion();	// every frame is filled anew
	if (!m_impl->inFrame) return;
	for (size_t b = 0; b < numBatches; ++b) {
		const gui::BatchInfo& batch = batches[b];
		if (batch.texture && batch.numQuads)
			m_impl->draw(*this, batch.isAdditiveBlend, static_cast<GlTexture*>(batch.texture), &quads[batch.startQuad],
				batch.numQuads, scale.width, scale.height, m_pixelScale);
		if (batch.callbackInfo.window && batch.callbackInfo.afterRenderCallback) {
			batch.callbackInfo.afterRenderCallback(batch.callbackInfo.window, batch.callbackInfo.dest, batch.callbackInfo.clip);
			m_impl->bound = false;
		}
	}
}

} // namespace fx::web
