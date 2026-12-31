#include "render/renderer3d.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>

#include "fx_sfxpkg.h"
#include "fx_single_sfxpkg.h"

#include <sfx/vk.h>

namespace fx {

namespace {

struct CameraUBO {
	glm::mat4 viewProj;
	glm::vec4 camPos, camRight, camUp, lightDir, sky;
	LightBlock lights;
};

struct MeshPush {
	glm::mat4 model;
	glm::vec4 color;
	glm::vec4 emissive;
	glm::ivec4 info;
};

// PARTICLE_BATCH in common.glsl. 128 bytes: the push constant space every
// Vulkan device has.
struct ParticlePush {
	glm::vec4 tint;
	glm::vec4 params;	// x: stretch, y: blend mode, z: orientation, w: shading
	glm::vec4 up;		// xyz: the emitter's up axis, w: emissive
	glm::vec4 atlas;	// x, y: tiles, z: erosion edge width
	glm::vec4 base;		// mesh particles: material base colour
	glm::vec4 node[3];	// mesh particles: rows of the node's matrix
};
static_assert(sizeof(ParticlePush) == 128, "particle push constants must fit the guaranteed 128 bytes");

struct ParticleInstance {
	glm::vec4 posSize;
	glm::vec4 color;
	glm::vec4 velRot;	// sprites: velocity and rotation in degrees; mesh particles: a quaternion
	glm::vec4 extra;	// x: atlas tile, y: erosion, z: a random number per particle
};

// fx.slang's DecalIn, the per-instance part.
struct DecalInstance {
	glm::vec4 rows[3];	// world -> the decal's unit box
	glm::vec4 color;
	glm::vec4 params;	// x: blend mode + flags, y: erosion, z: edge width, w: cos(max slope)
	glm::vec4 tile;		// corner and size, in texture space
	glm::vec4 surface;	// x: relief, y: depth, z: roughness, w: glow
};
// fx.slang's DECAL_ flags
constexpr int kDecalLit = 8, kDecalRelief = 16, kDecalSurface = 32, kDecalGlow = 64;

static_assert(sizeof(ParticleInstance) == GpuParticles::kInstanceSize, "sim.slang writes these");

constexpr uint32_t kQuadIndices = 6;

bool writesDepth(BlendMode blend)
{
	return blend == BlendMode::Cutout;
}

/// Blend modes that cover what is behind them, so can cast a shadow.
bool covers(BlendMode blend)
{
	return blend == BlendMode::Alpha || blend == BlendMode::Cutout || blend == BlendMode::Premultiplied;
}

// shadow_common.glsl's Shadow block.
constexpr uint32_t kShadowLights = 8;
struct ShadowUBO {
	glm::mat4 faceViewProj[kShadowLights * 6];
	glm::vec4 lightPos[kShadowLights];
};

// A ribbon's points are particles; the second binding is one point on.
const sfx::vk::VertexBinding kRibbonBindings[2] = {
	{ sizeof(ParticleInstance), VK_VERTEX_INPUT_RATE_INSTANCE },
	{ sizeof(ParticleInstance), VK_VERTEX_INPUT_RATE_INSTANCE },
};
const sfx::vk::VertexAttribute kRibbonAttributes[8] = {
	{ "PARTICLE", 0, 0, offsetof(ParticleInstance, posSize), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 1, 0, offsetof(ParticleInstance, color), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 2, 0, offsetof(ParticleInstance, velRot), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 3, 0, offsetof(ParticleInstance, extra), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "NEXT", 0, 1, offsetof(ParticleInstance, posSize), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "NEXT", 1, 1, offsetof(ParticleInstance, color), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "NEXT", 2, 1, offsetof(ParticleInstance, velRot), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "NEXT", 3, 1, offsetof(ParticleInstance, extra), VK_FORMAT_R32G32B32A32_SFLOAT },
};

// Vertex layouts, matched to fx.slang's inputs by semantic: lines, meshes,
// sprites (the particles as instances) and mesh particles (a model's
// vertices, with the particles as instances).
const sfx::vk::VertexBinding kLineBindings[1] = { { sizeof(LineVertex), VK_VERTEX_INPUT_RATE_VERTEX } };
const sfx::vk::VertexAttribute kLineAttributes[2] = {
	{ "POSITION", 0, 0, offsetof(LineVertex, pos), VK_FORMAT_R32G32B32_SFLOAT },
	{ "COLOR", 0, 0, offsetof(LineVertex, color), VK_FORMAT_R32G32B32A32_SFLOAT },
};
const sfx::vk::VertexBinding kMeshBindings[1] = { { sizeof(ModelVertex), VK_VERTEX_INPUT_RATE_VERTEX } };
const sfx::vk::VertexAttribute kMeshAttributes[5] = {
	{ "POSITION", 0, 0, offsetof(ModelVertex, pos), VK_FORMAT_R32G32B32_SFLOAT },
	{ "NORMAL", 0, 0, offsetof(ModelVertex, normal), VK_FORMAT_R32G32B32_SFLOAT },
	{ "TEXCOORD", 0, 0, offsetof(ModelVertex, uv), VK_FORMAT_R32G32_SFLOAT },
	{ "BLENDINDICES", 0, 0, offsetof(ModelVertex, joints), VK_FORMAT_R16G16B16A16_UINT },
	{ "BLENDWEIGHT", 0, 0, offsetof(ModelVertex, weights), VK_FORMAT_R32G32B32A32_SFLOAT },
};
const sfx::vk::VertexBinding kParticleBindings[1] = { { sizeof(ParticleInstance), VK_VERTEX_INPUT_RATE_INSTANCE } };
const sfx::vk::VertexAttribute kParticleAttributes[4] = {
	{ "PARTICLE", 0, 0, offsetof(ParticleInstance, posSize), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 1, 0, offsetof(ParticleInstance, color), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 2, 0, offsetof(ParticleInstance, velRot), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 3, 0, offsetof(ParticleInstance, extra), VK_FORMAT_R32G32B32A32_SFLOAT },
};
const sfx::vk::VertexBinding kParticleMeshBindings[2] = {
	{ sizeof(ModelVertex), VK_VERTEX_INPUT_RATE_VERTEX },
	{ sizeof(ParticleInstance), VK_VERTEX_INPUT_RATE_INSTANCE },
};
const sfx::vk::VertexAttribute kParticleMeshAttributes[7] = {
	{ "POSITION", 0, 0, offsetof(ModelVertex, pos), VK_FORMAT_R32G32B32_SFLOAT },
	{ "NORMAL", 0, 0, offsetof(ModelVertex, normal), VK_FORMAT_R32G32B32_SFLOAT },
	{ "TEXCOORD", 0, 0, offsetof(ModelVertex, uv), VK_FORMAT_R32G32_SFLOAT },
	{ "PARTICLE", 0, 1, offsetof(ParticleInstance, posSize), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 1, 1, offsetof(ParticleInstance, color), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 2, 1, offsetof(ParticleInstance, velRot), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 3, 1, offsetof(ParticleInstance, extra), VK_FORMAT_R32G32B32A32_SFLOAT },
};

const sfx::vk::VertexBinding kDecalBindings[2] = {
	{ sizeof(ModelVertex), VK_VERTEX_INPUT_RATE_VERTEX },
	{ sizeof(DecalInstance), VK_VERTEX_INPUT_RATE_INSTANCE },
};
const sfx::vk::VertexAttribute kDecalAttributes[11] = {
	{ "POSITION", 0, 0, offsetof(ModelVertex, pos), VK_FORMAT_R32G32B32_SFLOAT },
	{ "NORMAL", 0, 0, offsetof(ModelVertex, normal), VK_FORMAT_R32G32B32_SFLOAT },
	{ "BLENDINDICES", 0, 0, offsetof(ModelVertex, joints), VK_FORMAT_R16G16B16A16_UINT },
	{ "BLENDWEIGHT", 0, 0, offsetof(ModelVertex, weights), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "DECAL", 0, 1, offsetof(DecalInstance, rows) + 0 * sizeof(glm::vec4), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "DECAL", 1, 1, offsetof(DecalInstance, rows) + 1 * sizeof(glm::vec4), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "DECAL", 2, 1, offsetof(DecalInstance, rows) + 2 * sizeof(glm::vec4), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "DECAL", 3, 1, offsetof(DecalInstance, color), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "DECAL", 4, 1, offsetof(DecalInstance, params), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "DECAL", 5, 1, offsetof(DecalInstance, tile), VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "DECAL", 6, 1, offsetof(DecalInstance, surface), VK_FORMAT_R32G32B32A32_SFLOAT },
};

struct VertexLayout {
	std::span<const sfx::vk::VertexBinding> bindings;
	std::span<const sfx::vk::VertexAttribute> attributes;
};
VertexLayout vertexLayout(std::string_view technique)
{
	if (technique == "line") return { kLineBindings, kLineAttributes };
	if (technique == "particle") return { kParticleBindings, kParticleAttributes };
	if (technique == "ribbon") return { kRibbonBindings, kRibbonAttributes };
	if (technique == "decal") return { kDecalBindings, kDecalAttributes };
	if (technique == "floor") return {};
	if (technique.starts_with("particleMesh")) return { kParticleMeshBindings, kParticleMeshAttributes };
	return { kMeshBindings, kMeshAttributes };
}

constexpr int kKeepHigher = kBlendModeCount;	///< the higher of the two, for the floor pass

/// Colour blending for `blend`: -2 depth only (no colour), -1 opaque, else an
/// fx::BlendMode, or kKeepHigher. The shaders write what each mode's factors expect.
sfx::BlendTarget blendTarget(int blend)
{
	using F = sfx::BlendFactor;
	sfx::BlendTarget t;
	t.writeMask = blend == -2 ? 0 : 0xF;
	t.srcColor = F::Zero;
	t.dstColor = F::Zero;
	t.srcAlpha = F::One;
	t.dstAlpha = F::OneMinusSrcAlpha;
	if (blend < 0 || BlendMode(blend) == BlendMode::Cutout)
		return t;
	t.enable = 1;
	if (blend == kKeepHigher) {
		t.srcColor = t.dstColor = t.srcAlpha = t.dstAlpha = F::One;
		t.colorOp = t.alphaOp = sfx::BlendOp::Max;
		return t;
	}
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
		// the shaders output colour times alpha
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

constexpr uint32_t kMaxTextureSets = 512;
constexpr uint32_t kMaxDecalMapSets = 128;	// combinations of surface maps

/// What the descriptor set layouts and push range of a package are made of,
/// as sfx::vk::Effect merges them over every pass: (set, binding) -> kind,
/// count and stages, and the push block's size and stages. The renderer's
/// descriptor sets were made for one of these, so a reloaded package must
/// have the same.
struct LayoutSignature {
	std::map<std::pair<uint32_t, uint32_t>, std::tuple<sfx::BindingKind, uint32_t, uint32_t>> bindings;
	uint32_t pushSize = 0, pushStages = 0;
};

LayoutSignature layoutSignature(const sfx::Package& pkg)
{
	LayoutSignature sig;
	for (const sfx::PassRec& p : pkg.passes()) {
		for (const sfx::BindingRec& b : pkg.bindings(p)) {
			auto [it, fresh] = sig.bindings.try_emplace({ b.set, b.binding }, b.kind, b.count, 0u);
			std::get<2>(it->second) |= b.stageMask;
		}
		if (p.pushConstantBlock != sfx::kNone) {
			uint32_t stages = p.pushConstantStages;
			if (!stages)
				for (const sfx::StageRec& st : pkg.stages(p)) stages |= sfx::stageBit(st.stage);
			sig.pushStages |= stages;
			sig.pushSize = pkg.blocks()[p.pushConstantBlock].size[sfx::targetIndex(sfx::Target::SpirV)];
		}
	}
	return sig;
}

/// Empty when `next` can use the descriptor sets and push constants made for
/// `current`; else what differs, for an error message.
std::string layoutDifference(const sfx::Package& current, const sfx::Package& next)
{
	const LayoutSignature a = layoutSignature(current), b = layoutSignature(next);
	if (a.pushSize != b.pushSize)
		return "have a push block of " + std::to_string(b.pushSize) + " bytes, not " + std::to_string(a.pushSize);
	if (a.pushStages != b.pushStages)
		return "read the push block in other stages";
	for (const auto& [key, value] : a.bindings) {
		auto it = b.bindings.find(key);
		const std::string where = "set " + std::to_string(key.first) + " binding " + std::to_string(key.second);
		if (it == b.bindings.end())
			return "drop " + where;
		if (std::get<0>(it->second) != std::get<0>(value) || std::get<1>(it->second) != std::get<1>(value))
			return "change the type of " + where;
		if (std::get<2>(it->second) != std::get<2>(value))
			return "read " + where + " in other stages";
	}
	for (const auto& [key, value] : b.bindings)
		if (!a.bindings.count(key))
			return "add set " + std::to_string(key.first) + " binding " + std::to_string(key.second);
	return {};
}

} // namespace

Renderer3D::Renderer3D() = default;

// shutdown() releases the GPU objects, while the device is still there: the
// Effects would otherwise destroy theirs here, on a device that may be gone.
Renderer3D::~Renderer3D()
{
	assert(!m_fx && !m_fxMain && !m_fxShadow && "Renderer3D::shutdown() was not called");
}

bool Renderer3D::init(vk::Context& ctx, std::string& error)
{
	m_ctx = &ctx;
	m_dev = ctx.device();
	m_target = {};
	m_target.renderPass = ctx.renderPass();

	VkDescriptorPoolSize sizes[] = {
		{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * vk::Context::kFramesInFlight },
		{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, vk::Context::kFramesInFlight },
		{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxTextureSets + 3 * kMaxDecalMapSets },
	};
	VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	dpci.maxSets = kMaxTextureSets + kMaxDecalMapSets + vk::Context::kFramesInFlight;
	dpci.poolSizeCount = 3;
	dpci.pPoolSizes = sizes;
	if (vkCreateDescriptorPool(m_dev.device, &dpci, nullptr, &m_pool) != VK_SUCCESS) {
		error = "descriptor pool";
		return false;
	}

	// The package: its descriptor set layouts are the ones every set here is
	// allocated with, so they live as long as the renderer.
	{
		const bool multiview = ctx.multiviewEnabled();
		const unsigned char* bytes = multiview ? fx_sfxpkg : fx_single_sfxpkg;
		const size_t size = multiview ? fx_sfxpkg_size : fx_single_sfxpkg_size;
		std::string packageError;
		std::optional<sfx::Package> package = sfx::Package::fromMemory(
			std::span(reinterpret_cast<const std::byte*>(bytes), size), &packageError);
		if (!package) {
			error = "shader package: " + packageError;
			return false;
		}
		m_package = std::make_unique<sfx::Package>(*package);
		m_fx = std::make_unique<sfx::vk::Effect>(m_dev.device, std::move(*package));
		m_frameLayout = m_fx->setLayout(0);
		m_texLayout = m_fx->setLayout(1);
		m_decalMapLayout = m_fx->setLayout(2);
		const sfx::PassRec* mesh = m_fx->pass("mesh");
		const sfx::vk::PassLayout* layout = mesh ? m_fx->layout(*mesh) : nullptr;
		if (!m_frameLayout || !m_texLayout || !m_decalMapLayout || !layout) {
			error = "shader package layouts: " + m_fx->error();
			return false;
		}
		const size_t need = std::max(sizeof(MeshPush), sizeof(ParticlePush));
		if (layout->pushSize < need) {
			error = "shader package: push block of " + std::to_string(layout->pushSize)
				+ " bytes, MeshPush and ParticlePush need " + std::to_string(need);
			return false;
		}
		m_pushStages = layout->pushStages;
	}

	VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	sci.magFilter = VK_FILTER_LINEAR;
	sci.minFilter = VK_FILTER_LINEAR;
	sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
	sci.maxLod = 0.f;
	vkCreateSampler(m_dev.device, &sci, nullptr, &m_sampler);

	for (FrameData& f : m_frames) {
		f.camera.create(m_dev, sizeof(CameraUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true);
		f.shadow.create(m_dev, sizeof(ShadowUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true);
		std::memset(f.shadow.mapped, 0, sizeof(ShadowUBO));
		ensure(f.joints, f.jointsCapacity, 64 * sizeof(glm::mat4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
		ensure(f.instances, f.instancesCapacity, 1024 * sizeof(ParticleInstance), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
		ensure(f.lines, f.linesCapacity, 1024 * sizeof(LineVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
		ensure(f.decals, f.decalsCapacity, 16 * sizeof(DecalInstance), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
		VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
		ai.descriptorPool = m_pool;
		ai.descriptorSetCount = 1;
		ai.pSetLayouts = &m_frameLayout;
		vkAllocateDescriptorSets(m_dev.device, &ai, &f.set);
		writeFrameSet(f);
	}

	ModelVertex quad[4]{};
	for (int i = 0; i < 4; ++i) {
		quad[i].pos = glm::vec3(i == 1 || i == 2 ? 0.5f : -0.5f, 0.f, i >= 2 ? 0.5f : -0.5f);
		quad[i].normal = glm::vec3(0.f, 1.f, 0.f);
	}
	const uint32_t quadIndices[kQuadIndices] = { 0, 1, 2, 0, 2, 3 };
	vk::uploadBuffer(m_dev, m_quadVertices, quad, sizeof(quad), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	vk::uploadBuffer(m_dev, m_quadIndices, quadIndices, sizeof(quadIndices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

	const uint8_t white[4 * 4 * 4] = {
		255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 };
	ModelImage img;
	img.width = img.height = 4;
	img.rgba.assign(white, white + sizeof(white));
	m_white.reset(makeTexture(img, false));
	if (!m_white) {
		error = "white texture";
		return false;
	}
	m_gpuParticles = std::make_unique<GpuParticles>();
	std::string why;
	if (!m_gpuParticles->init(ctx, why)) {
		std::fprintf(stderr, "[render] particles are solved on the CPU: %s\n", why.c_str());
		m_gpuParticles.reset();
	}
	m_fluid = std::make_unique<FluidSurface>();
	if (!m_fluid->init(ctx, why)) {
		std::fprintf(stderr, "[render] liquids are drawn as sprites: %s\n", why.c_str());
		m_fluid.reset();
	}
	return createPipelines(error);
}

void Renderer3D::writeFrameSet(FrameData& f)
{
	VkDescriptorBufferInfo cam{ f.camera.buffer, 0, VK_WHOLE_SIZE };
	VkDescriptorBufferInfo joints{ f.joints.buffer, 0, VK_WHOLE_SIZE };
	VkDescriptorBufferInfo shadow{ f.shadow.buffer, 0, VK_WHOLE_SIZE };
	VkWriteDescriptorSet w[3]{};
	w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	w[0].dstSet = f.set;
	w[0].dstBinding = 0;
	w[0].descriptorCount = 1;
	w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	w[0].pBufferInfo = &cam;
	w[1] = w[0];
	w[1].dstBinding = 1;
	w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	w[1].pBufferInfo = &joints;
	w[2] = w[0];
	w[2].dstBinding = 2;
	w[2].pBufferInfo = &shadow;
	vkUpdateDescriptorSets(m_dev.device, 3, w, 0, nullptr);
}

void Renderer3D::ensure(vk::Buffer& buf, size_t& capacity, size_t bytes, VkBufferUsageFlags usage)
{
	if (buf && capacity >= bytes)
		return;
	size_t cap = std::max<size_t>(capacity, 1024);
	while (cap < bytes) cap *= 2;
	buf.create(m_dev, cap, usage, true);
	capacity = cap;
}

VkPipeline Renderer3D::makePipeline(const char* technique, int blend, bool depthWrite, bool lines)
{
	return makePipeline(technique, blend, depthWrite, lines, m_target, 1);
}

VkPipeline Renderer3D::makePipeline(const char* technique, int blend, bool depthWrite, bool lines,
	const Renderer3DTarget& target, uint32_t colorTargets)
{
	const sfx::PassRec* pass = m_fxMain->pass(technique);
	if (!pass)
		return VK_NULL_HANDLE;
	sfx::StateOverride state;
	for (uint32_t i = 0; i < colorTargets; ++i) state.targets[i] = blendTarget(blend);
	state.depthTest = true;
	state.depthWrite = depthWrite;
	state.depthCompare = sfx::CompareOp::LessEqual;
	state.cull = sfx::CullMode::None;
	state.frontFace = sfx::FrontFace::CounterClockwise;
	state.topology = lines ? sfx::Topology::LineList : sfx::Topology::TriangleList;
	const VkFormat color[2]{};	// undefined: the render pass says
	const VertexLayout vertices = vertexLayout(technique);
	sfx::vk::PipelineDesc desc;
	desc.colorFormats = std::span(color, colorTargets);
	desc.renderPass = target.renderPass;
	desc.subpass = target.subpass;
	desc.samples = target.samples;
	desc.vertexBindings = vertices.bindings;
	desc.vertexAttributes = vertices.attributes;
	desc.override = &state;
	return m_fxMain->graphicsPipeline(*pass, desc);
}

bool Renderer3D::createPipelines(std::string& error)
{
	m_fxMain = std::make_unique<sfx::vk::Effect>(m_dev.device, *m_package);
	auto layout = [&](const char* technique) {
		const sfx::PassRec* pass = m_fxMain->pass(technique);
		const sfx::vk::PassLayout* l = pass ? m_fxMain->layout(*pass) : nullptr;
		return l ? l->pipelineLayout : VK_NULL_HANDLE;
	};
	m_lineLayout = layout("line");
	m_meshLayout = layout("mesh");
	m_particleLayout = layout("particle");
	m_decalLayout = layout("decal");

	// lines, and the ground square another renderer drew (depth, no colour)
	m_linePipe = makePipeline("line", int(BlendMode::Alpha), false, true);
	m_groundDepth = makePipeline("line", -2, true);
	// meshes
	m_meshOpaque = makePipeline("mesh", -1, true);
	m_meshDepth = makePipeline("mesh", -2, true);
	for (int i = 0; i < kBlendModeCount; ++i)
		m_meshPipe[i] = makePipeline("mesh", i, writesDepth(BlendMode(i)));
	// particles
	for (int i = 0; i < kBlendModeCount; ++i)
		m_particlePipe[i] = makePipeline("particle", i, writesDepth(BlendMode(i)));
	for (int i = 0; i < kBlendModeCount; ++i)
		m_ribbonPipe[i] = makePipeline("ribbon", i, writesDepth(BlendMode(i)));
	// what the effect's lights add to another renderer's meshes and ground
	m_lightPipe = makePipeline("light", int(BlendMode::Screen), false);
	m_floorPipe = makePipeline("floor", kKeepHigher, false);
	// decals lie on what is there: they never write depth, cutout ones included
	for (int i = 0; i < kBlendModeCount; ++i)
		m_decalPipe[i] = makePipeline("decal", i, false);
	// mesh particles. The see-through modes only test depth. Alpha mesh
	// particles at full alpha are solid and hide each other by it, in a
	// pipeline of their own.
	for (int i = 0; i < kBlendModeCount; ++i)
		m_particleMeshPipe[i] = makePipeline("particleMesh", i, writesDepth(BlendMode(i)));
	m_particleMeshSolid = makePipeline("particleMesh", int(BlendMode::Alpha), true);

	// What can hide a liquid, in the pass that measures it.
	bool fluidOk = true;
	if (m_fluid) {
		static_assert(FluidSurface::kThicknessTargets == 2, "as makePipeline's formats");
		const Renderer3DTarget measure{ m_fluid->thicknessPass() };
		m_meshMeasure = makePipeline("mesh", -2, true, false, measure, FluidSurface::kThicknessTargets);
		m_groundMeasure = makePipeline("line", -2, true, false, measure, FluidSurface::kThicknessTargets);
		m_fluidPipe = m_fluid->makePipeline(m_target.renderPass, m_target.subpass, m_target.samples, error);
		fluidOk = m_meshMeasure && m_groundMeasure && m_fluidPipe;
	}

	bool ok = fluidOk && m_lineLayout && m_meshLayout && m_particleLayout && m_decalLayout
		&& m_linePipe && m_meshOpaque && m_particleMeshSolid && m_meshDepth && m_groundDepth
		&& m_lightPipe && m_floorPipe;
	for (int i = 0; i < kBlendModeCount; ++i)
		ok = ok && m_meshPipe[i] && m_particlePipe[i] && m_ribbonPipe[i] && m_particleMeshPipe[i] && m_decalPipe[i];
	if (!ok) {
		error = "pipeline creation failed:";
		for (const char* t : { "line", "mesh", "light", "decal", "particle", "ribbon", "particleMesh", "floor" })
			if (!m_fxMain->pass(t))
				error += std::string(" no technique '") + t + "' in the package;";
		error += " " + m_fxMain->error();
	}
	m_pipelinesOk = ok;
	return ok;
}

void Renderer3D::destroyPipelines()
{
	m_pipelinesOk = false;
	for (VkPipeline* p : { &m_linePipe, &m_meshOpaque, &m_particleMeshSolid, &m_meshDepth, &m_groundDepth, &m_lightPipe, &m_floorPipe,
			&m_meshMeasure, &m_groundMeasure, &m_fluidPipe })
		*p = VK_NULL_HANDLE;
	for (int i = 0; i < kBlendModeCount; ++i)
		m_meshPipe[i] = m_particlePipe[i] = m_ribbonPipe[i] = m_particleMeshPipe[i] = m_decalPipe[i] = VK_NULL_HANDLE;
	m_lineLayout = m_meshLayout = m_particleLayout = m_decalLayout = VK_NULL_HANDLE;
	m_fxMain.reset();	// owns the pipelines and their layouts
}

bool Renderer3D::reloadShaders(const sfx::Package& package, std::string& error)
{
	if (!m_fx) {
		error = "the renderer is not running";
		return false;
	}
	const auto same = [](std::span<const std::byte> a, std::span<const std::byte> b) {
		return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
	};
	if (m_package && same(m_package->bytes(), package.bytes()))
		return true;	// what is drawn already, as at start-up with fx.slang unedited
	if (const std::string why = layoutDifference(m_fx->package(), package); !why.empty()) {
		error = "the new shaders " + why + ": restart the editor to use them";
		return false;
	}
	m_ctx->waitIdle();
	std::unique_ptr<sfx::Package> old = std::move(m_package);
	m_package = std::make_unique<sfx::Package>(package);
	auto rebuild = [&](std::string& err) {
		destroyPipelines();
		destroyShadowPipelines();
		// createPipelines first: it sets m_pipelinesOk, the shadows need nothing of it
		return createPipelines(err) & createShadowPipelines(err);
	};
	if (rebuild(error))
		return true;
	// Back to the package that worked. Its pipelines were made before, so
	// this fails only if the device does.
	m_package = std::move(old);
	std::string again;
	if (!rebuild(again))
		error += "; restoring the old shaders failed too: " + again;
	return false;
}

bool Renderer3D::setTarget(const Renderer3DTarget& target, std::string& error)
{
	if (target == m_target && m_pipelinesOk)
		return true;
	m_ctx->waitIdle();
	destroyPipelines();
	m_target = target;
	return createPipelines(error);
}

bool Renderer3D::setShadowTarget(const Renderer3DShadowTarget& target, std::string& error)
{
	if (target == m_shadowTarget)
		return true;
	m_ctx->waitIdle();
	destroyShadowPipelines();
	m_shadowTarget = target;
	if (createShadowPipelines(error))
		return true;
	m_shadowTarget = {};	// so the next call tries again rather than taking the failure as built
	return false;
}

bool Renderer3D::createShadowPipelines(std::string& error)
{
	if (!m_shadowTarget.renderPass)
		return true;
	const bool mv = m_shadowTarget.multiview;
	if (mv && !m_package->findPass("meshShadowMV")) {
		error = "multiview shadow casters in a package cooked without them";
		return false;
	}
	m_fxShadow = std::make_unique<sfx::vk::Effect>(m_dev.device, *m_package);
	// What vsd-render's own shadow casters use, as fx.slang declares it: no
	// culling, depth LESS, no blending, R alone into the distance and nothing
	// into the rest.
	const VkFormat color[2] = { m_shadowTarget.colorFormat, VK_FORMAT_UNDEFINED };
	std::string missing;
	auto make = [&](const char* technique, VkPipelineLayout& layout) {
		const sfx::PassRec* pass = m_fxShadow->pass(technique);
		if (!pass)
			missing += std::string(" no technique '") + technique + "' in the package;";
		const sfx::vk::PassLayout* l = pass ? m_fxShadow->layout(*pass) : nullptr;
		if (!l)
			return VkPipeline(VK_NULL_HANDLE);
		layout = l->pipelineLayout;
		const VertexLayout vertices = vertexLayout(technique);
		sfx::vk::PipelineDesc desc;
		desc.colorFormats = std::span(color, std::min(m_shadowTarget.colorAttachments, 2u));
		desc.depthFormat = m_shadowTarget.depthFormat;
		desc.renderPass = m_shadowTarget.renderPass;
		desc.subpass = m_shadowTarget.subpass;
		desc.vertexBindings = vertices.bindings;
		desc.vertexAttributes = vertices.attributes;
		return m_fxShadow->graphicsPipeline(*pass, desc);
	};
	m_meshShadow = make(mv ? "meshShadowMV" : "meshShadow", m_meshShadowLayout);
	m_particleMeshShadow = make(mv ? "particleMeshShadowMV" : "particleMeshShadow", m_particleShadowLayout);
	if (!m_meshShadow || !m_particleMeshShadow) {
		error = "shadow pipeline creation failed:" + missing + " " + m_fxShadow->error();
		destroyShadowPipelines();
		return false;
	}
	return true;
}

void Renderer3D::destroyShadowPipelines()
{
	m_meshShadow = m_particleMeshShadow = VK_NULL_HANDLE;
	m_meshShadowLayout = m_particleShadowLayout = VK_NULL_HANDLE;
	m_fxShadow.reset();
}

Renderer3D::GpuTexture* Renderer3D::makeTexture(const ModelImage& img, bool srgb)
{
	if (img.width <= 0 || img.height <= 0 || img.rgba.size() < size_t(img.width) * img.height * 4)
		return nullptr;
	auto t = std::make_unique<GpuTexture>();
	if (!t->tex.create(m_dev, uint32_t(img.width), uint32_t(img.height), img.rgba.data(), srgb))
		return nullptr;
	VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	ai.descriptorPool = m_pool;
	ai.descriptorSetCount = 1;
	ai.pSetLayouts = &m_texLayout;
	if (vkAllocateDescriptorSets(m_dev.device, &ai, &t->set) != VK_SUCCESS) {
		t->tex.destroy(m_dev);
		return nullptr;
	}
	VkDescriptorImageInfo ii{ m_sampler, t->tex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
	VkWriteDescriptorSet w{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
	w.dstSet = t->set;
	w.descriptorCount = 1;
	w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	w.pImageInfo = &ii;
	vkUpdateDescriptorSets(m_dev.device, 1, &w, 0, nullptr);
	return t.release();
}

Renderer3D::GpuTexture* Renderer3D::particleTexture(const std::string& name, AssetCache& assets)
{
	auto it = m_particleTextures.find(name);
	if (it != m_particleTextures.end())
		return it->second ? it->second.get() : m_white.get();
	std::shared_ptr<const ModelImage> img = assets.texture(name);
	GpuTexture* t = img ? makeTexture(*img, false) : nullptr;
	m_particleTextures[name].reset(t);
	return t ? t : m_white.get();
}

/// Makes room in m_decalMaps for the combinations of maps that `decals` need:
/// an editing session goes through more than the pool holds.
void Renderer3D::keepDecalMaps(const std::vector<DecalDraw>& decals)
{
	std::set<DecalMapNames> wanted;
	for (const DecalDraw& d : decals) wanted.insert({ d.reliefMap, d.surfaceMap, d.glowMap });
	const size_t missing = size_t(std::count_if(wanted.begin(), wanted.end(),
		[&](const DecalMapNames& names) { return !m_decalMaps.count(names); }));
	if (!missing || m_decalMaps.size() + missing <= kMaxDecalMapSets)
		return;
	m_ctx->waitIdle();
	for (auto it = m_decalMaps.begin(); it != m_decalMaps.end();) {
		if (wanted.count(it->first)) {
			++it;
			continue;
		}
		vkFreeDescriptorSets(m_dev.device, m_pool, 1, &it->second);
		it = m_decalMaps.erase(it);
	}
}

VkDescriptorSet Renderer3D::decalMaps(const DecalDraw& d, AssetCache& assets)
{
	const DecalMapNames key{ d.reliefMap, d.surfaceMap, d.glowMap };
	if (const auto it = m_decalMaps.find(key); it != m_decalMaps.end())
		return it->second;
	VkDescriptorSet set = VK_NULL_HANDLE;
	VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	ai.descriptorPool = m_pool;
	ai.descriptorSetCount = 1;
	ai.pSetLayouts = &m_decalMapLayout;
	if (vkAllocateDescriptorSets(m_dev.device, &ai, &set) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	VkDescriptorImageInfo images[3];
	VkWriteDescriptorSet w[3]{};
	for (uint32_t i = 0; i < 3; ++i) {
		const GpuTexture* t = key[i].empty() ? m_white.get() : particleTexture(key[i], assets);
		images[i] = { m_sampler, t->tex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w[i].dstSet = set;
		w[i].dstBinding = i;
		w[i].descriptorCount = 1;
		w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		w[i].pImageInfo = &images[i];
	}
	vkUpdateDescriptorSets(m_dev.device, 3, w, 0, nullptr);
	m_decalMaps[key] = set;
	return set;
}

Renderer3D::GpuModel* Renderer3D::model(const std::shared_ptr<const Model>& m)
{
	auto it = m_models.find(m.get());
	if (it != m_models.end() && !it->second->source.expired())
		return it->second.get();
	auto g = std::make_unique<GpuModel>();
	g->source = m;
	vk::uploadBuffer(m_dev, g->vertices, m->vertices.data(), m->vertices.size() * sizeof(ModelVertex),
		VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	vk::uploadBuffer(m_dev, g->indices, m->indices.data(), m->indices.size() * sizeof(uint32_t),
		VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
	for (const ModelImage& img : m->images)
		g->images.emplace_back(makeTexture(img, true));
	GpuModel* raw = g.get();
	if (it != m_models.end()) {
		m_ctx->waitIdle();
		GpuModel& old = *it->second;
		old.vertices.destroy(m_dev);
		old.indices.destroy(m_dev);
		for (auto& t : old.images)
			if (t) {
				vkFreeDescriptorSets(m_dev.device, m_pool, 1, &t->set);
				t->tex.destroy(m_dev);
			}
		it->second = std::move(g);
	} else {
		m_models[m.get()] = std::move(g);
	}
	return raw;
}

void Renderer3D::prepare(const Renderer3DFrame& frame)
{
	const RenderList& list = *frame.list;
	AssetCache& assets = *frame.assets;
	const OrbitCamera& camera = *frame.camera;
	const float aspect = frame.aspect;
	m_frame = m_ctx->frameIndex();
	FrameData& f = m_frames[m_frame];
	m_meshCmds.clear();
	m_glassCmds.clear();
	m_particleCmds.clear();
	m_particleParts.clear();
	m_surfaceAt = kNoSurface;
	m_drawCalls = 0;

	// Files changed on disk: drop what was uploaded from them.
	if (assets.generation() != m_assetGeneration) {
		if (m_assetGeneration != 0) {
			m_ctx->waitIdle();
			for (auto& [key, set] : m_decalMaps) vkFreeDescriptorSets(m_dev.device, m_pool, 1, &set);
			m_decalMaps.clear();
			for (auto& [name, t] : m_particleTextures)
				if (t) {
					vkFreeDescriptorSets(m_dev.device, m_pool, 1, &t->set);
					t->tex.destroy(m_dev);
				}
			m_particleTextures.clear();
		}
		m_assetGeneration = assets.generation();
	}
	// Models whose source is gone (reloaded or unused).
	for (auto it = m_models.begin(); it != m_models.end();) {
		if (it->second->source.expired()) {
			m_ctx->waitIdle();
			GpuModel& g = *it->second;
			g.vertices.destroy(m_dev);
			g.indices.destroy(m_dev);
			for (auto& t : g.images)
				if (t) {
					vkFreeDescriptorSets(m_dev.device, m_pool, 1, &t->set);
					t->tex.destroy(m_dev);
				}
			it = m_models.erase(it);
		} else {
			++it;
		}
	}

	// camera
	const glm::mat4 view = camera.view();
	const glm::mat4 proj = camera.projection(aspect);
	CameraUBO ubo;
	ubo.viewProj = proj * view;
	const glm::vec3 eye = camera.position();
	ubo.camPos = glm::vec4(eye, 1.f);
	ubo.camRight = glm::vec4(view[0][0], view[1][0], view[2][0], 0.f);
	ubo.camUp = glm::vec4(view[0][1], view[1][1], view[2][1], 0.f);
	ubo.lightDir = glm::vec4(glm::normalize(frame.lightDir), 0.f);
	ubo.sky = glm::vec4(frame.background, frame.hdr ? 1.f : 0.f);
	m_hdr = frame.hdr;
	ubo.lights = lightBlock(list.lights);
	std::memcpy(f.camera.mapped, &ubo, sizeof(ubo));

	// joints
	const size_t jointBytes = std::max<size_t>(list.joints.size(), 1) * sizeof(glm::mat4);
	if (!f.joints || f.jointsCapacity < jointBytes) {
		m_ctx->waitIdle();
		ensure(f.joints, f.jointsCapacity, jointBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
		writeFrameSet(f);
	}
	if (!list.joints.empty())
		std::memcpy(f.joints.mapped, list.joints.data(), list.joints.size() * sizeof(glm::mat4));

	// meshes
	for (size_t mi = 0; mi < list.meshes.size(); ++mi) {
		const MeshDraw& md = list.meshes[mi];
		if (!md.model)
			continue;
		GpuModel* g = model(md.model);
		if (!g || !g->vertices)
			continue;
		const Model& m = *md.model;
		for (size_t ni = 0; ni < md.nodes.size(); ++ni) {
			const MeshNodeDraw& nd = md.nodes[ni];
			if (nd.mesh < 0 || nd.mesh >= int(m.meshes.size()))
				continue;
			const bool depthOnly = frame.skipNode && frame.skipNode(mi, ni);
			if (depthOnly && !(frame.depthOnlyNode && frame.depthOnlyNode(mi, ni))) {
				// the other renderer's glass: only the decals need to know of it
				if (!list.decals.empty())
					for (const ModelPrimitive& p : m.meshes[nd.mesh].primitives) {
						MeshCmd c{};
						c.model = g;
						c.prim = &p;
						c.world = nd.world;
						c.jointOffset = p.skinned && nd.jointOffset >= 0 && nd.jointCount > 0 ? nd.jointOffset : -1;
						c.jointCount = c.jointOffset >= 0 ? nd.jointCount : 0;
						c.blend = BlendMode::Alpha;
						c.depthOnly = true;
						c.texture = m_white->set;
						m_glassCmds.push_back(c);
					}
				continue;
			}
			for (const ModelPrimitive& p : m.meshes[nd.mesh].primitives) {
				MeshCmd c{};
				c.model = g;
				c.prim = &p;
				c.world = nd.world;
				const ModelMaterial* mat = p.material >= 0 && p.material < int(m.materials.size()) ? &m.materials[p.material] : nullptr;
				const glm::vec4 base = mat ? mat->baseColor : glm::vec4(1.f);
				c.color = base * md.tint;
				if (md.blend == BlendMode::Alpha)
			c.color.a *= 1.f - md.glass;	// no refraction here: glass is see-through
				const glm::vec3 emissive = (mat ? mat->emissive : glm::vec3(0.f)) + glm::vec3(c.color) * md.emissive;
				c.emissive = glm::vec4(emissive * md.tint.a, md.unlit ? 1.f : 0.f);
				c.jointOffset = p.skinned && nd.jointOffset >= 0 && nd.jointCount > 0 ? nd.jointOffset : -1;
				c.jointCount = c.jointOffset >= 0 ? nd.jointCount : 0;
				c.blend = md.blend;
				c.opaque = md.blend == BlendMode::Cutout
					|| (md.blend == BlendMode::Alpha && c.color.a >= 0.999f && !(mat && mat->blend));
				c.castsShadow = !depthOnly && !md.unlit && covers(md.blend) && c.color.a >= 0.5f;
				c.depthOnly = depthOnly;
				c.base = base;
				c.tint = md.tint;
				c.doubleSided = mat && mat->doubleSided;
				c.texture = m_white->set;
				if (mat && mat->baseColorImage >= 0 && mat->baseColorImage < int(g->images.size()) && g->images[mat->baseColorImage])
					c.texture = g->images[mat->baseColorImage]->set;
				const glm::vec4 centre = ubo.viewProj * nd.world * glm::vec4((m.boundsMin + m.boundsMax) * 0.5f, 1.f);
				c.depth = centre.w;
				// A cutout's holes would catch the decal in mid-air: leave it out.
				c.receivesDecals = c.blend != BlendMode::Cutout && (c.opaque || depthOnly);
				m_meshCmds.push_back(c);
			}
		}
	}
	// depth only, then opaque, then transparent back to front
	std::stable_sort(m_meshCmds.begin(), m_meshCmds.end(), [](const MeshCmd& a, const MeshCmd& b) {
		if (a.depthOnly != b.depthOnly) return a.depthOnly;
		if (a.opaque != b.opaque) return a.opaque;
		if (!a.opaque) return a.depth > b.depth;
		return false;
	});

	prepareDecals(frame, f);

	// The part of another renderer's ground the lights reach.
	m_lightsShown = !list.lights.empty();
	m_litGround.reset();
	m_groundColor = frame.groundColor;
	if (frame.groundDepth > 0.f && eye.y > 0.f) {
		glm::vec2 mn(frame.groundDepth), mx(-frame.groundDepth);
		for (const LightDraw& l : list.lights) {
			if (std::abs(l.pos.y) >= l.range) continue;
			const glm::vec2 at(l.pos.x, l.pos.z);
			mn = glm::min(mn, glm::max(at - l.range, glm::vec2(-frame.groundDepth)));
			mx = glm::max(mx, glm::min(at + l.range, glm::vec2(frame.groundDepth)));
		}
		if (mn.x < mx.x && mn.y < mx.y)
			m_litGround = glm::translate(glm::mat4(1.f), glm::vec3((mn.x + mx.x) * 0.5f, 0.f, (mn.y + mx.y) * 0.5f))
				* glm::scale(glm::mat4(1.f), glm::vec3(mx.x - mn.x, 1.f, mx.y - mn.y));
	}

	// particles
	const size_t instBytes = std::max<size_t>(list.particles.size(), 1) * sizeof(ParticleInstance);
	if (f.instancesCapacity < instBytes) {
		m_ctx->waitIdle();
		ensure(f.instances, f.instancesCapacity, instBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	}
	ParticleInstance* inst = static_cast<ParticleInstance*>(f.instances.mapped);
	std::vector<uint32_t> order;
	std::vector<float> depth;
	std::vector<glm::mat4> globals;
	uint32_t written = 0;
	if (m_gpuParticles) m_gpuParticles->beginFrame();
	for (const ParticleBatch& b : list.batches) {
		if (b.streamed ? !m_gpuParticles : b.count == 0 || b.first + b.count > list.particles.size())
			continue;
		const bool surface = b.surface && m_fluid;
		// a ribbon's points stay in their order
		const bool sorted = !surface && !b.ribbon && (b.blend == BlendMode::Alpha || b.blend == BlendMode::Premultiplied);
		order.resize(b.count);
		std::iota(order.begin(), order.end(), uint32_t(b.first));
		if (sorted) {
			depth.resize(list.particles.size());
			for (uint32_t i : order)
				depth[i] = glm::dot(list.particles[i].pos - eye, list.particles[i].pos - eye);
			std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t c) { return depth[a] > depth[c]; });
		}
		ParticleCmd pc{};
		pc.texture = particleTexture(b.texture, assets)->set;
		pc.blend = b.blend;
		pc.tint = b.tint;
		pc.params = glm::vec4(b.stretch, float(int(b.blend)), float(int(b.orient)), float(int(b.shading)));
		pc.up = glm::vec4(b.up, b.emissive);
		pc.atlas = glm::vec4(float(std::max(b.tilesX, 1)), float(std::max(b.tilesY, 1)), b.softEdge, 0.f);
		pc.instances = f.instances.buffer;
		pc.first = written;
		pc.partFirst = uint32_t(m_particleParts.size());
		pc.surface = surface;
		pc.ribbon = b.ribbon;
		if (b.ribbon) pc.params.z = b.blade ? 1.f : 0.f;
		pc.smoothing = b.smoothing;
		// Rim shading fades the middle out, unlit draws are light: only lit
		// particles are solid enough to cast.
		pc.castsShadow = !b.ribbon && covers(b.blend) && b.shading == ParticleShading::Lit && b.tint.a >= 0.5f;
		if (b.mesh && (pc.model = model(b.mesh)) != nullptr && pc.model->vertices) {
			const Model& m = *b.mesh;
			m.globals(m.restPose(), globals);
			for (size_t n = 0; n < m.nodes.size(); ++n) {
				const ModelNode& node = m.nodes[n];
				if (node.mesh < 0 || size_t(node.mesh) >= m.meshes.size())
					continue;
				// rows, so three vec4 carry it; skinned meshes are drawn as modelled
				const glm::mat4 rows = glm::transpose(node.skin >= 0 ? glm::mat4(1.f) : globals[n]);
				for (const ModelPrimitive& p : m.meshes[size_t(node.mesh)].primitives) {
					const ModelMaterial* mat = p.material >= 0 && p.material < int(m.materials.size()) ? &m.materials[p.material] : nullptr;
					ParticlePart part{};
					part.prim = &p;
					part.base = mat ? mat->baseColor : glm::vec4(1.f);
					part.node[0] = rows[0];
					part.node[1] = rows[1];
					part.node[2] = rows[2];
					part.texture = m_white->set;
					part.seeThrough = part.base.a < 0.999f || (mat && mat->blend);
					if (mat && mat->baseColorImage >= 0 && mat->baseColorImage < int(pc.model->images.size())
						&& pc.model->images[mat->baseColorImage])
						part.texture = pc.model->images[mat->baseColorImage]->set;
					m_particleParts.push_back(part);
				}
			}
		} else {
			pc.model = nullptr;
		}
		pc.partCount = uint32_t(m_particleParts.size()) - pc.partFirst;
		auto write = [&](uint32_t i) {
			const ParticleVisual& v = list.particles[i];
			glm::vec4 turn(v.vel, v.rotation);
			if (pc.model) {
				const glm::quat q = meshParticleRotation(b.orient, v.vel, v.rotation, v.id, b.up);
				turn = glm::vec4(q.x, q.y, q.z, q.w);
			}
			inst[written++] = { glm::vec4(v.pos, v.size), v.color, turn,
				glm::vec4(v.frame, v.erosion, particleRandom(v.id), 0.f) };
		};
		// Alpha mesh particles at full alpha go first, writing depth; the
		// fading ones follow, back to front, and only test it.
		const bool split = pc.model && b.blend == BlendMode::Alpha && b.shading != ParticleShading::Rim
			&& b.tint.a >= 0.999f;
		if (b.streamed) {
			GpuParticles::Look look;
			look.eye = eye;
			look.up = b.up;
			look.mesh = pc.model != nullptr;
			look.sorted = sorted;
			look.split = split;
			const GpuParticles::Drawn drawn = m_gpuParticles->run(m_ctx->cmd(), *b.streamed, look);
			pc.instances = drawn.instances;
			pc.count = drawn.count;
			pc.first = 0;
			if (split) {
				pc.solid = true;
				m_particleCmds.push_back(pc);
				pc.solid = false;
				pc.first = drawn.rest;
			}
			m_particleCmds.push_back(pc);
			continue;
		}
		auto solid = [&](uint32_t i) { return list.particles[i].color.a >= 0.999f; };
		if (split) {
			for (uint32_t i : order)
				if (solid(i)) write(i);
			if (written > pc.first) {
				ParticleCmd sc = pc;
				sc.count = written - pc.first;
				sc.solid = true;
				m_particleCmds.push_back(sc);
				pc.first = written;
			}
		}
		for (uint32_t i : order)
			if (!split || !solid(i)) write(i);
		pc.count = written - pc.first;
		if (b.ribbon) --pc.count;	// the strips between them
		pc.solid = false;
		m_particleCmds.push_back(pc);
	}

	// lines: grid, then the caller's
	std::vector<LineVertex> all;
	if (frame.grid == GridLines::Full) {
		const int n = 10;
		for (int i = -n; i <= n; ++i) {
			const float a = i == 0 ? 0.f : (i % 5 == 0 ? 0.22f : 0.1f);
			if (a > 0.f) {
				const glm::vec4 c(0.6f, 0.65f, 0.75f, a);
				all.push_back({ { float(i), 0.f, float(-n) }, c });
				all.push_back({ { float(i), 0.f, float(n) }, c });
				all.push_back({ { float(-n), 0.f, float(i) }, c });
				all.push_back({ { float(n), 0.f, float(i) }, c });
			}
		}
	}
	if (frame.grid != GridLines::None) {
		// Axes alone are drawn over someone else's ground: lift them off it.
		const int n = 10;
		const float y = frame.grid == GridLines::Axes ? 0.004f : 0.f;
		all.push_back({ { float(-n), y, 0.f }, { 0.9f, 0.3f, 0.3f, 0.6f } });
		all.push_back({ { float(n), y, 0.f }, { 0.9f, 0.3f, 0.3f, 0.6f } });
		all.push_back({ { 0.f, y, float(-n) }, { 0.3f, 0.5f, 0.95f, 0.6f } });
		all.push_back({ { 0.f, y, float(n) }, { 0.3f, 0.5f, 0.95f, 0.6f } });
	}
	if (frame.lines)
		all.insert(all.end(), frame.lines->begin(), frame.lines->end());
	m_lineCount = uint32_t(all.size());
	m_groundCount = 0;
	if (frame.groundDepth > 0.f) {
		const float h = frame.groundDepth;
		const glm::vec4 c(0.f);
		for (glm::vec2 v : { glm::vec2(-h, -h), glm::vec2(h, -h), glm::vec2(h, h), glm::vec2(-h, -h), glm::vec2(h, h), glm::vec2(-h, h) })
			all.push_back({ { v.x, 0.f, v.y }, c });
		m_groundCount = 6;
	}
	const size_t lineBytes = std::max<size_t>(all.size(), 1) * sizeof(LineVertex);
	if (f.linesCapacity < lineBytes) {
		m_ctx->waitIdle();
		ensure(f.lines, f.linesCapacity, lineBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	}
	if (!all.empty())
		std::memcpy(f.lines.mapped, all.data(), all.size() * sizeof(LineVertex));

	prepareSurface(frame);
}

void Renderer3D::prepareSurface(const Renderer3DFrame& frame)
{
	std::vector<FluidSurface::Balls> balls;
	size_t at = kNoSurface;
	for (size_t i = 0; i < m_particleCmds.size(); ++i) {
		const ParticleCmd& c = m_particleCmds[i];
		if (!c.surface || !c.count)
			continue;
		if (at == kNoSurface) at = i;
		balls.push_back({ c.instances, c.first, c.count, c.tint, c.params.x, c.up.w, c.smoothing });
	}
	if (balls.empty() || !m_pipelinesOk)
		return;

	FluidSurface::View view;
	view.view = frame.camera->view();
	view.proj = frame.camera->projection(frame.aspect);
	view.lightDir = frame.lightDir;
	view.background = frame.background;
	view.extent = frame.extent;
	view.hdr = frame.hdr;
	const bool measured = m_fluid->measure(m_ctx->cmd(), view, balls, [&](VkCommandBuffer cmd) {
		drawGroundDepth(cmd, m_groundMeasure);
		const FrameData& f = m_frames[m_frame];
		const VkDeviceSize zero = 0;
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshMeasure);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshLayout, 0, 1, &f.set, 0, nullptr);
		for (const MeshCmd& c : m_meshCmds) {
			if (!c.depthOnly && !c.opaque)
				continue;
			vkCmdBindVertexBuffers(cmd, 0, 1, &c.model->vertices.buffer, &zero);
			vkCmdBindIndexBuffer(cmd, c.model->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshLayout, 1, 1, &c.texture, 0, nullptr);
			const MeshPush push{ c.world, c.color, c.emissive, glm::ivec4(c.jointOffset, int(c.blend), c.jointCount, 0) };
			vkCmdPushConstants(cmd, m_meshLayout, m_pushStages, 0, sizeof(push), &push);
			vkCmdDrawIndexed(cmd, c.prim->indexCount, 1, c.prim->firstIndex, c.prim->vertexOffset, 0);
			++m_drawCalls;
		}
	});
	if (measured) m_surfaceAt = at;
}

void Renderer3D::drawGroundDepth(VkCommandBuffer cmd, VkPipeline pipeline)
{
	if (!m_groundCount)
		return;
	const FrameData& f = m_frames[m_frame];
	const VkDeviceSize zero = 0;
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_lineLayout, 0, 1, &f.set, 0, nullptr);
	vkCmdBindVertexBuffers(cmd, 0, 1, &f.lines.buffer, &zero);
	vkCmdDraw(cmd, m_groundCount, 1, m_lineCount, 0);
	++m_drawCalls;
}

void Renderer3D::prepareDecals(const Renderer3DFrame& frame, FrameData& f)
{
	const RenderList& list = *frame.list;
	m_decalCmds.clear();
	const size_t bytes = std::max<size_t>(list.decals.size(), 1) * sizeof(DecalInstance);
	if (f.decalsCapacity < bytes) {
		m_ctx->waitIdle();
		ensure(f.decals, f.decalsCapacity, bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	}
	keepDecalMaps(list.decals);
	DecalInstance* inst = static_cast<DecalInstance*>(f.decals.mapped);
	// Another renderer's ground ends somewhere; without one it goes on.
	const float half = frame.groundDepth > 0.f ? frame.groundDepth : 1e6f;
	const bool aboveGround = frame.camera->position().y > 0.f;
	for (const DecalDraw& d : list.decals) {
		const float det = glm::determinant(glm::mat3(d.world));
		if (d.color.a <= 0.002f || !std::isfinite(det) || std::abs(det) < 1e-12f)
			continue;
		// the box's extent in the world
		const glm::vec3 centre(d.world[3]);
		const glm::vec3 reach = 0.5f * (glm::abs(glm::vec3(d.world[0])) + glm::abs(glm::vec3(d.world[1]))
			+ glm::abs(glm::vec3(d.world[2])));
		const glm::vec3 mn = centre - reach, mx = centre + reach;

		DecalCmd c{};
		const float x0 = std::max(mn.x, -half), x1 = std::min(mx.x, half);
		const float z0 = std::max(mn.z, -half), z1 = std::min(mx.z, half);
		c.onGround = aboveGround && mn.y <= 0.f && mx.y >= 0.f && x0 < x1 && z0 < z1;
		if (c.onGround)
			c.ground = glm::translate(glm::mat4(1.f), glm::vec3((x0 + x1) * 0.5f, 0.f, (z0 + z1) * 0.5f))
				* glm::scale(glm::mat4(1.f), glm::vec3(x1 - x0, 1.f, z1 - z0));
		c.onMeshes = d.meshes;
		// An empty list of maps binds white ones: the shader does not read them.
		c.texture = particleTexture(d.texture, *frame.assets)->set;
		c.maps = decalMaps(d, *frame.assets);
		if (!c.maps)
			continue;	// out of descriptor sets
		const bool glows = !d.glowMap.empty() && d.glow > 0.f;
		// Paint with a glow covers by its alpha and adds the glow in full.
		c.blend = glows && d.blend == BlendMode::Alpha ? BlendMode::Premultiplied : d.blend;
		c.instance = uint32_t(m_decalCmds.size());

		const glm::mat4 rows = glm::transpose(glm::inverse(d.world));
		const int tilesX = std::max(d.tilesX, 1), tilesY = std::max(d.tilesY, 1);
		const int tile = int(d.frame + 0.5f) % (tilesX * tilesY);
		DecalInstance& i = inst[c.instance];
		i.rows[0] = rows[0];
		i.rows[1] = rows[1];
		i.rows[2] = rows[2];
		i.color = d.color;
		const int flags = (d.lit ? kDecalLit : 0) | (d.reliefMap.empty() ? 0 : kDecalRelief)
			| (d.surfaceMap.empty() ? 0 : kDecalSurface) | (glows ? kDecalGlow : 0);
		i.params = glm::vec4(float(int(c.blend) + flags), d.erosion, d.softEdge, std::cos(glm::radians(d.maxSlope)));
		i.surface = glm::vec4(d.relief, d.depth, d.roughness, d.glow);
		i.tile = glm::vec4(float(tile % tilesX) / float(tilesX), float(tile / tilesX) / float(tilesY),
			1.f / float(tilesX), 1.f / float(tilesY));
		m_decalCmds.push_back(c);
	}
}

void Renderer3D::record(VkCommandBuffer cmd, const VkRect2D& rect, const glm::vec3* background)
{
	recordBehind(cmd, rect, background);
	recordFront(cmd, rect);
}

void Renderer3D::takeBackdrop(VkCommandBuffer cmd, VkImage image)
{
	if (wantsBackdrop()) m_fluid->takeBackdrop(cmd, image);
}

void Renderer3D::recordBehind(VkCommandBuffer cmd, const VkRect2D& rect, const glm::vec3* background)
{
	// A failed setTarget() leaves some pipelines null: draw nothing.
	if (rect.extent.width == 0 || rect.extent.height == 0 || !m_pipelinesOk)
		return;
	FrameData& f = m_frames[m_frame];

	if (background) {
		VkClearAttachment clears[2]{};
		clears[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		clears[0].colorAttachment = 0;
		clears[0].clearValue.color = { { background->r, background->g, background->b, 1.f } };
		clears[1].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		clears[1].clearValue.depthStencil = { 1.f, 0 };
		VkClearRect cr{ rect, 0, 1 };
		vkCmdClearAttachments(cmd, 2, clears, 1, &cr);
	}

	VkViewport vp{ float(rect.offset.x), float(rect.offset.y), float(rect.extent.width), float(rect.extent.height), 0.f, 1.f };
	vkCmdSetViewport(cmd, 0, 1, &vp);
	vkCmdSetScissor(cmd, 0, 1, &rect);
	const VkDeviceSize zero = 0;

	// what another renderer drew: depth only, so the effect is hidden behind it
	drawGroundDepth(cmd, m_groundDepth);

	VkPipeline bound = VK_NULL_HANDLE;
	const GpuModel* boundModel = nullptr;
	auto drawMesh = [&](const MeshCmd& c) {
		if (keepAboveZero(cmd, c.depthOnly || c.opaque ? BlendMode::Cutout : c.blend)) bound = VK_NULL_HANDLE;
		VkPipeline p = c.depthOnly ? m_meshDepth
			: c.opaque && c.blend != BlendMode::Cutout ? m_meshOpaque : m_meshPipe[int(c.blend)];
		if (p != bound) {
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshLayout, 0, 1, &f.set, 0, nullptr);
			bound = p;
			boundModel = nullptr;
		}
		if (c.model != boundModel) {
			vkCmdBindVertexBuffers(cmd, 0, 1, &c.model->vertices.buffer, &zero);
			vkCmdBindIndexBuffer(cmd, c.model->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
			boundModel = c.model;
		}
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshLayout, 1, 1, &c.texture, 0, nullptr);
		MeshPush push{ c.world, c.color, c.emissive, glm::ivec4(c.jointOffset, int(c.blend), c.jointCount, 0) };
		vkCmdPushConstants(cmd, m_meshLayout, m_pushStages, 0, sizeof(push), &push);
		vkCmdDrawIndexed(cmd, c.prim->indexCount, 1, c.prim->firstIndex, c.prim->vertexOffset, 0);
		++m_drawCalls;
	};
	// Meshes another renderer drew write their depth before the lines, so
	// the grid is hidden behind them too.
	for (const MeshCmd& c : m_meshCmds)
		if (c.depthOnly)
			drawMesh(c);

	// The effect's lights on them and on its ground.
	if (m_lightsShown) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_lightPipe);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshLayout, 0, 1, &f.set, 0, nullptr);
		auto draw = [&](VkBuffer vertices, VkBuffer indices, VkDescriptorSet texture, const MeshPush& push,
						uint32_t indexCount, uint32_t firstIndex, int32_t vertexOffset) {
			vkCmdBindVertexBuffers(cmd, 0, 1, &vertices, &zero);
			vkCmdBindIndexBuffer(cmd, indices, 0, VK_INDEX_TYPE_UINT32);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshLayout, 1, 1, &texture, 0, nullptr);
			vkCmdPushConstants(cmd, m_meshLayout, m_pushStages, 0, sizeof(push), &push);
			vkCmdDrawIndexed(cmd, indexCount, 1, firstIndex, vertexOffset, 0);
			++m_drawCalls;
		};
		if (m_litGround)
			draw(m_quadVertices.buffer, m_quadIndices.buffer, m_white->set,
				{ *m_litGround, glm::vec4(1.f), glm::vec4(m_groundColor, 0.f), glm::ivec4(-1, 0, 0, 0) }, kQuadIndices, 0, 0);
		for (const MeshCmd& c : m_meshCmds)
			if (c.depthOnly && c.emissive.w < 0.5f)	// not unlit
				draw(c.model->vertices.buffer, c.model->indices.buffer, c.texture,
					{ c.world, c.tint, c.base, glm::ivec4(c.jointOffset, 0, c.jointCount, c.doubleSided ? 1 : 0) },
					c.prim->indexCount, c.prim->firstIndex, c.prim->vertexOffset);
		bound = VK_NULL_HANDLE;
		boundModel = nullptr;
	}

	// grid and guide lines under the effect
	if (m_lineCount) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_linePipe);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_lineLayout, 0, 1, &f.set, 0, nullptr);
		vkCmdBindVertexBuffers(cmd, 0, 1, &f.lines.buffer, &zero);
		vkCmdDraw(cmd, m_lineCount, 1, 0, 0);
		++m_drawCalls;
		bound = VK_NULL_HANDLE;	// the mesh layout's sets need binding again
		boundModel = nullptr;
	}

	for (const MeshCmd& c : m_meshCmds)
		if (!c.depthOnly && c.opaque)
			drawMesh(c);

	// Decals go over the solid meshes and the grid, under everything see-through.
	const bool maskGlass = !m_decalCmds.empty() && !m_glassCmds.empty();
	if (maskGlass) {
		bound = VK_NULL_HANDLE;
		for (const MeshCmd& c : m_glassCmds)
			drawMesh(c);
	}
	for (const DecalCmd& d : m_decalCmds) {
		keepAboveZero(cmd, d.blend);
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_decalPipe[int(d.blend)]);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_decalLayout, 0, 1, &f.set, 0, nullptr);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_decalLayout, 1, 1, &d.texture, 0, nullptr);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_decalLayout, 2, 1, &d.maps, 0, nullptr);
		vkCmdBindVertexBuffers(cmd, 1, 1, &f.decals.buffer, &zero);
		auto draw = [&](VkBuffer vertices, VkBuffer indices, const glm::mat4& world, int jointOffset, int jointCount,
						uint32_t indexCount, uint32_t firstIndex, int32_t vertexOffset) {
			vkCmdBindVertexBuffers(cmd, 0, 1, &vertices, &zero);
			vkCmdBindIndexBuffer(cmd, indices, 0, VK_INDEX_TYPE_UINT32);
			const MeshPush push{ world, glm::vec4(1.f), glm::vec4(0.f), glm::ivec4(jointOffset, 0, jointCount, 0) };
			vkCmdPushConstants(cmd, m_decalLayout, m_pushStages, 0, sizeof(push), &push);
			vkCmdDrawIndexed(cmd, indexCount, 1, firstIndex, vertexOffset, d.instance);
			++m_drawCalls;
		};
		if (d.onGround)
			draw(m_quadVertices.buffer, m_quadIndices.buffer, d.ground, -1, 0, kQuadIndices, 0, 0);
		if (d.onMeshes)
			for (const MeshCmd& c : m_meshCmds)
				if (c.receivesDecals)
					draw(c.model->vertices.buffer, c.model->indices.buffer, c.world, c.jointOffset, c.jointCount,
						c.prim->indexCount, c.prim->firstIndex, c.prim->vertexOffset);
	}

	// The effects see through the other renderer's glass, as without decals:
	// start the depth again, leaving the glass out. Depth only, so the decals
	// stay; cutouts keep their holes, as that pipeline discards them too.
	if (maskGlass) {
		VkClearAttachment depthClear{};
		depthClear.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		depthClear.clearValue.depthStencil = { 1.f, 0 };
		const VkClearRect clearRect{ rect, 0, 1 };
		vkCmdClearAttachments(cmd, 1, &depthClear, 1, &clearRect);
		drawGroundDepth(cmd, m_groundDepth);
		bound = VK_NULL_HANDLE;
		for (MeshCmd c : m_meshCmds)
			if (c.depthOnly || c.opaque) {
				c.depthOnly = true;
				drawMesh(c);
			}
	}

	bound = VK_NULL_HANDLE;
	boundModel = nullptr;
	for (const MeshCmd& c : m_meshCmds)
		if (!c.depthOnly && !c.opaque)
			drawMesh(c);

	recordParticles(cmd, 0, std::min(m_surfaceAt, m_particleCmds.size()));
}

void Renderer3D::recordFront(VkCommandBuffer cmd, const VkRect2D& rect)
{
	if (!wantsBackdrop() || rect.extent.width == 0 || rect.extent.height == 0 || !m_pipelinesOk)
		return;	// recordBehind() drew it all
	VkViewport vp{ float(rect.offset.x), float(rect.offset.y), float(rect.extent.width), float(rect.extent.height), 0.f, 1.f };
	vkCmdSetViewport(cmd, 0, 1, &vp);
	vkCmdSetScissor(cmd, 0, 1, &rect);
	m_fluid->draw(cmd, m_fluidPipe);
	++m_drawCalls;
	recordParticles(cmd, m_surfaceAt, m_particleCmds.size());
}

void Renderer3D::recordParticles(VkCommandBuffer cmd, size_t first, size_t last)
{
	const FrameData& f = m_frames[m_frame];
	const VkDeviceSize zero = 0;
	const VkShaderStageFlags stages = m_pushStages;
	VkPipeline bound = VK_NULL_HANDLE;
	const GpuModel* boundModel = nullptr;
	VkBuffer boundInstances = VK_NULL_HANDLE;
	for (size_t n = first; n < last; ++n) {
		const ParticleCmd& c = m_particleCmds[n];
		if (!c.count || (c.model && !c.partCount) || (c.surface && wantsBackdrop()))
			continue;
		VkPipeline p = c.model ? m_particleMeshPipe[int(c.blend)] : m_particlePipe[int(c.blend)];
		if (c.ribbon) p = m_ribbonPipe[int(c.blend)];
		if (keepAboveZero(cmd, c.blend)) bound = VK_NULL_HANDLE;
		if (p != bound || c.instances != boundInstances) {
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_particleLayout, 0, 1, &f.set, 0, nullptr);
			vkCmdBindVertexBuffers(cmd, c.model ? 1 : 0, 1, &c.instances, &zero);
			if (c.ribbon) {
				const VkDeviceSize next = sizeof(ParticleInstance);
				vkCmdBindVertexBuffers(cmd, 1, 1, &c.instances, &next);
			}
			bound = p;
			boundInstances = c.instances;
			boundModel = nullptr;
		}
		ParticlePush push{};
		push.tint = c.tint;
		push.params = c.params;
		push.up = c.up;
		push.atlas = c.atlas;
		if (!c.model) {
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_particleLayout, 1, 1, &c.texture, 0, nullptr);
			vkCmdPushConstants(cmd, m_particleLayout, stages, 0, sizeof(push), &push);
			vkCmdDraw(cmd, 6, c.count, 0, c.first);
			++m_drawCalls;
			continue;
		}
		if (c.model != boundModel) {
			vkCmdBindVertexBuffers(cmd, 0, 1, &c.model->vertices.buffer, &zero);
			vkCmdBindIndexBuffer(cmd, c.model->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
			boundModel = c.model;
		}
		for (uint32_t i = 0; i < c.partCount; ++i) {
			const ParticlePart& part = m_particleParts[c.partFirst + i];
			if (c.solid) {
				// pipelines share the layout: the sets and buffers stay bound
				VkPipeline pp = part.seeThrough ? p : m_particleMeshSolid;
				if (pp != bound) {
					vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pp);
					bound = pp;
				}
			}
			push.base = part.base;
			push.node[0] = part.node[0];
			push.node[1] = part.node[1];
			push.node[2] = part.node[2];
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_particleLayout, 1, 1, &part.texture, 0, nullptr);
			vkCmdPushConstants(cmd, m_particleLayout, stages, 0, sizeof(push), &push);
			vkCmdDrawIndexed(cmd, part.prim->indexCount, c.count, part.prim->firstIndex, part.prim->vertexOffset, c.first);
			++m_drawCalls;
		}
	}
	keepAboveZero(cmd, BlendMode::Cutout);
}

bool Renderer3D::keepAboveZero(VkCommandBuffer cmd, BlendMode next)
{
	const bool raise = m_belowZero && next != BlendMode::Subtract;
	m_belowZero = m_hdr && next == BlendMode::Subtract;
	if (!raise)
		return false;
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_floorPipe);
	vkCmdDraw(cmd, 3, 1, 0, 0);
	++m_drawCalls;
	return true;
}

void Renderer3D::recordShadow(VkCommandBuffer cmd, uint32_t view, uint32_t viewCount,
	const glm::mat4* faceViewProj, const glm::vec4* lightPos)
{
	if (!m_meshShadow || !faceViewProj || !lightPos)
		return;
	FrameData& f = m_frames[m_frame];
	// The same for every face of the frame: the GPU reads it after submit.
	ShadowUBO* u = static_cast<ShadowUBO*>(f.shadow.mapped);
	const uint32_t views = std::min(viewCount, kShadowLights * 6);
	std::memcpy(u->faceViewProj, faceViewProj, views * sizeof(glm::mat4));
	std::memcpy(u->lightPos, lightPos, ((views + 5) / 6) * sizeof(glm::vec4));
	const int pushedView = view == UINT32_MAX ? 0 : int(view);
	const VkShaderStageFlags stages = m_pushStages;
	const VkDeviceSize zero = 0;

	bool bound = false;
	const GpuModel* boundModel = nullptr;
	for (const MeshCmd& c : m_meshCmds) {
		if (!c.castsShadow)
			continue;
		if (!bound) {
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshShadow);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshShadowLayout, 0, 1, &f.set, 0, nullptr);
			bound = true;
		}
		if (c.model != boundModel) {
			vkCmdBindVertexBuffers(cmd, 0, 1, &c.model->vertices.buffer, &zero);
			vkCmdBindIndexBuffer(cmd, c.model->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
			boundModel = c.model;
		}
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshShadowLayout, 1, 1, &c.texture, 0, nullptr);
		MeshPush push{ c.world, c.color, c.emissive, glm::ivec4(c.jointOffset, int(c.blend), c.jointCount, pushedView) };
		vkCmdPushConstants(cmd, m_meshShadowLayout, stages, 0, sizeof(push), &push);
		vkCmdDrawIndexed(cmd, c.prim->indexCount, 1, c.prim->firstIndex, c.prim->vertexOffset, 0);
		++m_drawCalls;
	}

	bound = false;
	boundModel = nullptr;
	VkBuffer boundInstances = VK_NULL_HANDLE;
	for (const ParticleCmd& c : m_particleCmds) {
		if (!c.castsShadow || !c.model || !c.count || !c.partCount)
			continue;
		if (!bound) {
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_particleMeshShadow);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_particleShadowLayout, 0, 1, &f.set, 0, nullptr);
			bound = true;
		}
		if (c.instances != boundInstances) {
			vkCmdBindVertexBuffers(cmd, 1, 1, &c.instances, &zero);
			boundInstances = c.instances;
		}
		if (c.model != boundModel) {
			vkCmdBindVertexBuffers(cmd, 0, 1, &c.model->vertices.buffer, &zero);
			vkCmdBindIndexBuffer(cmd, c.model->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
			boundModel = c.model;
		}
		ParticlePush push{};
		push.tint = c.tint;
		push.params = c.params;
		push.up = c.up;
		push.atlas = glm::vec4(glm::vec3(c.atlas), float(pushedView));
		for (uint32_t i = 0; i < c.partCount; ++i) {
			const ParticlePart& part = m_particleParts[c.partFirst + i];
			push.base = part.base;
			push.node[0] = part.node[0];
			push.node[1] = part.node[1];
			push.node[2] = part.node[2];
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_particleShadowLayout, 1, 1, &part.texture, 0, nullptr);
			vkCmdPushConstants(cmd, m_particleShadowLayout, stages, 0, sizeof(push), &push);
			vkCmdDrawIndexed(cmd, part.prim->indexCount, c.count, part.prim->firstIndex, part.prim->vertexOffset, c.first);
			++m_drawCalls;
		}
	}
}

void Renderer3D::shutdown()
{
	if (!m_dev.device)
		return;
	m_ctx->waitIdle();
	auto freeTex = [&](GpuTexture* t) {
		if (t) t->tex.destroy(m_dev);
	};
	m_gpuParticles.reset();
	m_fluid.reset();
	m_quadVertices.destroy(m_dev);
	m_quadIndices.destroy(m_dev);
	freeTex(m_white.get());
	m_white.reset();
	for (auto& [n, t] : m_particleTextures) freeTex(t.get());
	m_particleTextures.clear();
	for (auto& [k, g] : m_models) {
		g->vertices.destroy(m_dev);
		g->indices.destroy(m_dev);
		for (auto& t : g->images) freeTex(t.get());
	}
	m_models.clear();
	for (FrameData& f : m_frames) {
		f.camera.destroy(m_dev);
		f.joints.destroy(m_dev);
		f.instances.destroy(m_dev);
		f.lines.destroy(m_dev);
		f.decals.destroy(m_dev);
		f.shadow.destroy(m_dev);
	}
	destroyPipelines();
	destroyShadowPipelines();
	m_shadowTarget = {};
	if (m_sampler) vkDestroySampler(m_dev.device, m_sampler, nullptr);
	if (m_pool) vkDestroyDescriptorPool(m_dev.device, m_pool, nullptr);
	m_fx.reset();
	m_package.reset();	// the set layouts, after the sets
	m_frameLayout = m_texLayout = m_decalMapLayout = VK_NULL_HANDLE;
	m_sampler = VK_NULL_HANDLE;
	m_pool = VK_NULL_HANDLE;
	m_dev = vk::Device{};
}

} // namespace fx
