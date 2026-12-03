#include "render/renderer3d.h"

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cstring>
#include <numeric>

#include "line_frag.h"
#include "line_vert.h"
#include "mesh_frag.h"
#include "mesh_vert.h"
#include "particle_frag.h"
#include "particle_mesh_frag.h"
#include "particle_mesh_vert.h"
#include "particle_vert.h"
#include "mesh_shadow_vert.h"
#include "mesh_shadow_mv_vert.h"
#include "particle_mesh_shadow_vert.h"
#include "particle_mesh_shadow_mv_vert.h"
#include "shadow_frag.h"

namespace fx {

namespace {

struct CameraUBO {
	glm::mat4 viewProj;
	glm::vec4 camPos, camRight, camUp, lightDir;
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

// Vertex layouts: meshes, and mesh particles (a model's vertices with the
// particles as instances).
const VkVertexInputBindingDescription kMeshBinding{ 0, sizeof(ModelVertex), VK_VERTEX_INPUT_RATE_VERTEX };
const VkVertexInputAttributeDescription kMeshAttributes[5] = {
	{ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ModelVertex, pos) },
	{ 1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ModelVertex, normal) },
	{ 2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ModelVertex, uv) },
	{ 3, 0, VK_FORMAT_R16G16B16A16_UINT, offsetof(ModelVertex, joints) },
	{ 4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ModelVertex, weights) },
};
const VkVertexInputBindingDescription kParticleMeshBindings[2] = {
	{ 0, sizeof(ModelVertex), VK_VERTEX_INPUT_RATE_VERTEX },
	{ 1, sizeof(ParticleInstance), VK_VERTEX_INPUT_RATE_INSTANCE },
};
const VkVertexInputAttributeDescription kParticleMeshAttributes[7] = {
	{ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ModelVertex, pos) },
	{ 1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ModelVertex, normal) },
	{ 2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ModelVertex, uv) },
	{ 3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, posSize) },
	{ 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, color) },
	{ 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, velRot) },
	{ 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, extra) },
};

VkPipelineVertexInputStateCreateInfo vertexInput(const VkVertexInputBindingDescription* bindings, uint32_t bindingCount,
	const VkVertexInputAttributeDescription* attributes, uint32_t attributeCount)
{
	VkPipelineVertexInputStateCreateInfo in{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	in.vertexBindingDescriptionCount = bindingCount;
	in.pVertexBindingDescriptions = bindings;
	in.vertexAttributeDescriptionCount = attributeCount;
	in.pVertexAttributeDescriptions = attributes;
	return in;
}

constexpr uint32_t kMaxTextureSets = 512;

} // namespace

bool Renderer3D::init(vk::Context& ctx, std::string& error)
{
	m_ctx = &ctx;
	m_dev = ctx.device();
	m_target = {};
	m_target.renderPass = ctx.renderPass();

	VkDescriptorPoolSize sizes[] = {
		{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * vk::Context::kFramesInFlight },
		{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, vk::Context::kFramesInFlight },
		{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxTextureSets },
	};
	VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	dpci.maxSets = kMaxTextureSets + vk::Context::kFramesInFlight;
	dpci.poolSizeCount = 3;
	dpci.pPoolSizes = sizes;
	if (vkCreateDescriptorPool(m_dev.device, &dpci, nullptr, &m_pool) != VK_SUCCESS) {
		error = "descriptor pool";
		return false;
	}

	VkDescriptorSetLayoutBinding frameBindings[3]{};
	frameBindings[0].binding = 0;
	frameBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	frameBindings[0].descriptorCount = 1;
	frameBindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	frameBindings[1].binding = 1;
	frameBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	frameBindings[1].descriptorCount = 1;
	frameBindings[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
	frameBindings[2].binding = 2;
	frameBindings[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	frameBindings[2].descriptorCount = 1;
	frameBindings[2].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	VkDescriptorSetLayoutCreateInfo dslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	dslci.bindingCount = 3;
	dslci.pBindings = frameBindings;
	vkCreateDescriptorSetLayout(m_dev.device, &dslci, nullptr, &m_frameLayout);

	VkDescriptorSetLayoutBinding texBinding{};
	texBinding.binding = 0;
	texBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	texBinding.descriptorCount = 1;
	texBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	dslci.bindingCount = 1;
	dslci.pBindings = &texBinding;
	vkCreateDescriptorSetLayout(m_dev.device, &dslci, nullptr, &m_texLayout);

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
		VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
		ai.descriptorPool = m_pool;
		ai.descriptorSetCount = 1;
		ai.pSetLayouts = &m_frameLayout;
		vkAllocateDescriptorSets(m_dev.device, &ai, &f.set);
		writeFrameSet(f);
	}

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

VkPipeline Renderer3D::makePipeline(VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout,
	const VkPipelineVertexInputStateCreateInfo& input, VkPrimitiveTopology topo, int blend, bool depthWrite)
{
	VkPipelineShaderStageCreateInfo stages[2]{};
	stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vs;
	stages[0].pName = "main";
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fs;
	stages[1].pName = "main";

	VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	ia.topology = topo;
	VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	vp.viewportCount = 1;
	vp.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	rs.polygonMode = VK_POLYGON_MODE_FILL;
	rs.cullMode = VK_CULL_MODE_NONE;
	rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	rs.lineWidth = 1.f;
	VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	ms.rasterizationSamples = m_target.samples;
	VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	ds.depthTestEnable = VK_TRUE;
	ds.depthWriteEnable = depthWrite ? VK_TRUE : VK_FALSE;
	ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

	// blend: -2 depth only (no colour), -1 opaque, else fx::BlendMode
	VkPipelineColorBlendAttachmentState cb{};
	cb.colorWriteMask = blend == -2 ? 0
		: VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	cb.colorBlendOp = cb.alphaBlendOp = VK_BLEND_OP_ADD;
	cb.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	cb.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	if (blend >= 0 && BlendMode(blend) != BlendMode::Cutout) {
		cb.blendEnable = VK_TRUE;
		switch (BlendMode(blend)) {
		case BlendMode::Alpha:
			cb.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
			cb.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			break;
		case BlendMode::Additive:
			cb.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
			cb.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
			cb.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
			break;
		case BlendMode::Premultiplied:
			cb.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
			cb.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			break;
		case BlendMode::Multiply:
			cb.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
			cb.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
			cb.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			cb.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
			break;
		case BlendMode::Screen:
			// the shaders output colour times alpha
			cb.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
			cb.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
			break;
		case BlendMode::Subtract:
			cb.colorBlendOp = VK_BLEND_OP_REVERSE_SUBTRACT;
			cb.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
			cb.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
			cb.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
			cb.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
			break;
		case BlendMode::Cutout: break;
		}
	}
	VkPipelineColorBlendStateCreateInfo cbs{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	cbs.attachmentCount = 1;
	cbs.pAttachments = &cb;
	const VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dy{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dy.dynamicStateCount = 2;
	dy.pDynamicStates = dyn;

	VkGraphicsPipelineCreateInfo pci{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	pci.stageCount = 2;
	pci.pStages = stages;
	pci.pVertexInputState = &input;
	pci.pInputAssemblyState = &ia;
	pci.pViewportState = &vp;
	pci.pRasterizationState = &rs;
	pci.pMultisampleState = &ms;
	pci.pDepthStencilState = &ds;
	pci.pColorBlendState = &cbs;
	pci.pDynamicState = &dy;
	pci.layout = layout;
	pci.renderPass = m_target.renderPass;
	pci.subpass = m_target.subpass;
	VkPipeline p = VK_NULL_HANDLE;
	vkCreateGraphicsPipelines(m_dev.device, VK_NULL_HANDLE, 1, &pci, nullptr, &p);
	return p;
}

bool Renderer3D::createPipelines(std::string& error)
{
	auto layout = [&](std::initializer_list<VkDescriptorSetLayout> sets, uint32_t pushBytes, VkShaderStageFlags stages) {
		VkPushConstantRange range{ stages, 0, pushBytes };
		std::vector<VkDescriptorSetLayout> s(sets);
		VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
		plci.setLayoutCount = uint32_t(s.size());
		plci.pSetLayouts = s.data();
		plci.pushConstantRangeCount = pushBytes ? 1 : 0;
		plci.pPushConstantRanges = &range;
		VkPipelineLayout l = VK_NULL_HANDLE;
		vkCreatePipelineLayout(m_dev.device, &plci, nullptr, &l);
		return l;
	};
	const VkShaderStageFlags both = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	if (!m_lineLayout) {
		m_lineLayout = layout({ m_frameLayout }, 0, 0);
		m_meshLayout = layout({ m_frameLayout, m_texLayout }, sizeof(MeshPush), both);
		m_particleLayout = layout({ m_frameLayout, m_texLayout }, sizeof(ParticlePush), both);
	}

	VkShaderModule lineVS = vk::createShader(m_dev.device, line_vert_spv, sizeof(line_vert_spv));
	VkShaderModule lineFS = vk::createShader(m_dev.device, line_frag_spv, sizeof(line_frag_spv));
	VkShaderModule meshVS = vk::createShader(m_dev.device, mesh_vert_spv, sizeof(mesh_vert_spv));
	VkShaderModule meshFS = vk::createShader(m_dev.device, mesh_frag_spv, sizeof(mesh_frag_spv));
	VkShaderModule partVS = vk::createShader(m_dev.device, particle_vert_spv, sizeof(particle_vert_spv));
	VkShaderModule partFS = vk::createShader(m_dev.device, particle_frag_spv, sizeof(particle_frag_spv));
	VkShaderModule partMeshVS = vk::createShader(m_dev.device, particle_mesh_vert_spv, sizeof(particle_mesh_vert_spv));
	VkShaderModule partMeshFS = vk::createShader(m_dev.device, particle_mesh_frag_spv, sizeof(particle_mesh_frag_spv));

	// lines
	{
		VkVertexInputBindingDescription b{ 0, sizeof(LineVertex), VK_VERTEX_INPUT_RATE_VERTEX };
		VkVertexInputAttributeDescription a[2] = {
			{ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(LineVertex, pos) },
			{ 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(LineVertex, color) },
		};
		VkPipelineVertexInputStateCreateInfo in{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
		in.vertexBindingDescriptionCount = 1;
		in.pVertexBindingDescriptions = &b;
		in.vertexAttributeDescriptionCount = 2;
		in.pVertexAttributeDescriptions = a;
		m_linePipe = makePipeline(lineVS, lineFS, m_lineLayout, in, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, int(BlendMode::Alpha), false);
		m_groundDepth = makePipeline(lineVS, lineFS, m_lineLayout, in, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, -2, true);
	}
	// meshes
	{
		const VkPipelineVertexInputStateCreateInfo in = vertexInput(&kMeshBinding, 1, kMeshAttributes, 5);
		m_meshOpaque = makePipeline(meshVS, meshFS, m_meshLayout, in, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, -1, true);
		m_meshDepth = makePipeline(meshVS, meshFS, m_meshLayout, in, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, -2, true);
		for (int i = 0; i < kBlendModeCount; ++i)
			m_meshPipe[i] = makePipeline(meshVS, meshFS, m_meshLayout, in, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, i,
				writesDepth(BlendMode(i)));
	}
	// particles
	{
		VkVertexInputBindingDescription b{ 0, sizeof(ParticleInstance), VK_VERTEX_INPUT_RATE_INSTANCE };
		VkVertexInputAttributeDescription a[4] = {
			{ 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, posSize) },
			{ 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, color) },
			{ 2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, velRot) },
			{ 3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, extra) },
		};
		VkPipelineVertexInputStateCreateInfo in{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
		in.vertexBindingDescriptionCount = 1;
		in.pVertexBindingDescriptions = &b;
		in.vertexAttributeDescriptionCount = 4;
		in.pVertexAttributeDescriptions = a;
		for (int i = 0; i < kBlendModeCount; ++i)
			m_particlePipe[i] = makePipeline(partVS, partFS, m_particleLayout, in, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, i,
				writesDepth(BlendMode(i)));
	}
	// mesh particles: a model's vertices, with the particles as instances
	{
		const VkPipelineVertexInputStateCreateInfo in = vertexInput(kParticleMeshBindings, 2, kParticleMeshAttributes, 7);
		// The see-through modes only test depth. Alpha mesh particles at full
		// alpha are solid and hide each other by it, in a pipeline of their own.
		for (int i = 0; i < kBlendModeCount; ++i)
			m_particleMeshPipe[i] = makePipeline(partMeshVS, partMeshFS, m_particleLayout, in, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, i,
				writesDepth(BlendMode(i)));
		m_particleMeshSolid = makePipeline(partMeshVS, partMeshFS, m_particleLayout, in, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
			int(BlendMode::Alpha), true);
	}

	for (VkShaderModule m : { lineVS, lineFS, meshVS, meshFS, partVS, partFS, partMeshVS, partMeshFS })
		vkDestroyShaderModule(m_dev.device, m, nullptr);

	bool ok = m_linePipe && m_meshOpaque && m_particleMeshSolid && m_meshDepth && m_groundDepth;
	for (int i = 0; i < kBlendModeCount; ++i)
		ok = ok && m_meshPipe[i] && m_particlePipe[i] && m_particleMeshPipe[i];
	if (!ok)
		error = "pipeline creation failed";
	m_pipelinesOk = ok;
	return ok;
}

void Renderer3D::destroyPipelines()
{
	m_pipelinesOk = false;
	for (VkPipeline* p : { &m_linePipe, &m_meshOpaque, &m_particleMeshSolid, &m_meshDepth, &m_groundDepth }) {
		if (*p) vkDestroyPipeline(m_dev.device, *p, nullptr);
		*p = VK_NULL_HANDLE;
	}
	for (int i = 0; i < kBlendModeCount; ++i)
		for (VkPipeline* p : { &m_meshPipe[i], &m_particlePipe[i], &m_particleMeshPipe[i] }) {
			if (*p) vkDestroyPipeline(m_dev.device, *p, nullptr);
			*p = VK_NULL_HANDLE;
		}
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
	return createShadowPipelines(error);
}

bool Renderer3D::createShadowPipelines(std::string& error)
{
	if (!m_shadowTarget.renderPass)
		return true;
	const bool mv = m_shadowTarget.multiview;
	VkShaderModule meshVS = mv ? vk::createShader(m_dev.device, mesh_shadow_mv_vert_spv, sizeof(mesh_shadow_mv_vert_spv))
		: vk::createShader(m_dev.device, mesh_shadow_vert_spv, sizeof(mesh_shadow_vert_spv));
	VkShaderModule partVS = mv ? vk::createShader(m_dev.device, particle_mesh_shadow_mv_vert_spv, sizeof(particle_mesh_shadow_mv_vert_spv))
		: vk::createShader(m_dev.device, particle_mesh_shadow_vert_spv, sizeof(particle_mesh_shadow_vert_spv));
	VkShaderModule fs = vk::createShader(m_dev.device, shadow_frag_spv, sizeof(shadow_frag_spv));

	// What vsd-render's own shadow casters use: no culling, depth LESS, no
	// blending, R alone into the distance and nothing into the rest.
	auto make = [&](VkShaderModule vs, VkPipelineLayout layout, const VkPipelineVertexInputStateCreateInfo& input) {
		VkPipelineShaderStageCreateInfo stages[2]{};
		stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
		stages[0].module = vs;
		stages[0].pName = "main";
		stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
		stages[1].module = fs;
		stages[1].pName = "main";
		VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
		ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
		vp.viewportCount = 1;
		vp.scissorCount = 1;
		VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
		rs.polygonMode = VK_POLYGON_MODE_FILL;
		rs.cullMode = VK_CULL_MODE_NONE;
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
		rs.lineWidth = 1.f;
		VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
		ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
		VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
		ds.depthTestEnable = VK_TRUE;
		ds.depthWriteEnable = VK_TRUE;
		ds.depthCompareOp = VK_COMPARE_OP_LESS;
		VkPipelineColorBlendAttachmentState cb[2]{};
		cb[0].colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
		VkPipelineColorBlendStateCreateInfo cbs{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
		cbs.attachmentCount = std::min(m_shadowTarget.colorAttachments, 2u);
		cbs.pAttachments = cb;
		const VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
		VkPipelineDynamicStateCreateInfo dy{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
		dy.dynamicStateCount = 2;
		dy.pDynamicStates = dyn;
		VkGraphicsPipelineCreateInfo pci{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
		pci.stageCount = 2;
		pci.pStages = stages;
		pci.pVertexInputState = &input;
		pci.pInputAssemblyState = &ia;
		pci.pViewportState = &vp;
		pci.pRasterizationState = &rs;
		pci.pMultisampleState = &ms;
		pci.pDepthStencilState = &ds;
		pci.pColorBlendState = &cbs;
		pci.pDynamicState = &dy;
		pci.layout = layout;
		pci.renderPass = m_shadowTarget.renderPass;
		pci.subpass = m_shadowTarget.subpass;
		VkPipeline p = VK_NULL_HANDLE;
		vkCreateGraphicsPipelines(m_dev.device, VK_NULL_HANDLE, 1, &pci, nullptr, &p);
		return p;
	};
	m_meshShadow = make(meshVS, m_meshLayout, vertexInput(&kMeshBinding, 1, kMeshAttributes, 5));
	m_particleMeshShadow = make(partVS, m_particleLayout, vertexInput(kParticleMeshBindings, 2, kParticleMeshAttributes, 7));
	for (VkShaderModule m : { meshVS, partVS, fs })
		vkDestroyShaderModule(m_dev.device, m, nullptr);
	if (!m_meshShadow || !m_particleMeshShadow) {
		destroyShadowPipelines();
		error = "shadow pipeline creation failed";
		return false;
	}
	return true;
}

void Renderer3D::destroyShadowPipelines()
{
	for (VkPipeline* p : { &m_meshShadow, &m_particleMeshShadow }) {
		if (*p) vkDestroyPipeline(m_dev.device, *p, nullptr);
		*p = VK_NULL_HANDLE;
	}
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
	m_particleCmds.clear();
	m_particleParts.clear();
	m_drawCalls = 0;

	// Files changed on disk: drop what was uploaded from them.
	if (assets.generation() != m_assetGeneration) {
		if (m_assetGeneration != 0) {
			m_ctx->waitIdle();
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
			if (depthOnly && !(frame.depthOnlyNode && frame.depthOnlyNode(mi, ni)))
				continue;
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
				c.texture = m_white->set;
				if (mat && mat->baseColorImage >= 0 && mat->baseColorImage < int(g->images.size()) && g->images[mat->baseColorImage])
					c.texture = g->images[mat->baseColorImage]->set;
				const glm::vec4 centre = ubo.viewProj * nd.world * glm::vec4((m.boundsMin + m.boundsMax) * 0.5f, 1.f);
				c.depth = centre.w;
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
	for (const ParticleBatch& b : list.batches) {
		if (b.count == 0 || b.first + b.count > list.particles.size())
			continue;
		order.resize(b.count);
		std::iota(order.begin(), order.end(), uint32_t(b.first));
		if (b.blend == BlendMode::Alpha || b.blend == BlendMode::Premultiplied) {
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
		pc.first = written;
		pc.partFirst = uint32_t(m_particleParts.size());
		// Rim shading fades the middle out, unlit draws are light: only lit
		// particles are solid enough to cast.
		pc.castsShadow = covers(b.blend) && b.shading == ParticleShading::Lit && b.tint.a >= 0.5f;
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
}

void Renderer3D::record(VkCommandBuffer cmd, const VkRect2D& rect, const glm::vec3* background)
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
	if (m_groundCount) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_groundDepth);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_lineLayout, 0, 1, &f.set, 0, nullptr);
		vkCmdBindVertexBuffers(cmd, 0, 1, &f.lines.buffer, &zero);
		vkCmdDraw(cmd, m_groundCount, 1, m_lineCount, 0);
		++m_drawCalls;
	}

	VkPipeline bound = VK_NULL_HANDLE;
	const GpuModel* boundModel = nullptr;
	auto drawMesh = [&](const MeshCmd& c) {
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
		vkCmdPushConstants(cmd, m_meshLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
		vkCmdDrawIndexed(cmd, c.prim->indexCount, 1, c.prim->firstIndex, c.prim->vertexOffset, 0);
		++m_drawCalls;
	};
	// Meshes another renderer drew write their depth before the lines, so
	// the grid is hidden behind them too.
	for (const MeshCmd& c : m_meshCmds)
		if (c.depthOnly)
			drawMesh(c);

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
		if (!c.depthOnly)
			drawMesh(c);

	bound = VK_NULL_HANDLE;
	boundModel = nullptr;
	const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	for (const ParticleCmd& c : m_particleCmds) {
		if (!c.count || (c.model && !c.partCount))
			continue;
		VkPipeline p = c.model ? m_particleMeshPipe[int(c.blend)] : m_particlePipe[int(c.blend)];
		if (p != bound) {
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_particleLayout, 0, 1, &f.set, 0, nullptr);
			if (c.model)
				vkCmdBindVertexBuffers(cmd, 1, 1, &f.instances.buffer, &zero);
			else
				vkCmdBindVertexBuffers(cmd, 0, 1, &f.instances.buffer, &zero);
			bound = p;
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
	const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	const VkDeviceSize zero = 0;

	bool bound = false;
	const GpuModel* boundModel = nullptr;
	for (const MeshCmd& c : m_meshCmds) {
		if (!c.castsShadow)
			continue;
		if (!bound) {
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshShadow);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshLayout, 0, 1, &f.set, 0, nullptr);
			bound = true;
		}
		if (c.model != boundModel) {
			vkCmdBindVertexBuffers(cmd, 0, 1, &c.model->vertices.buffer, &zero);
			vkCmdBindIndexBuffer(cmd, c.model->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
			boundModel = c.model;
		}
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshLayout, 1, 1, &c.texture, 0, nullptr);
		MeshPush push{ c.world, c.color, c.emissive, glm::ivec4(c.jointOffset, int(c.blend), c.jointCount, pushedView) };
		vkCmdPushConstants(cmd, m_meshLayout, stages, 0, sizeof(push), &push);
		vkCmdDrawIndexed(cmd, c.prim->indexCount, 1, c.prim->firstIndex, c.prim->vertexOffset, 0);
		++m_drawCalls;
	}

	bound = false;
	boundModel = nullptr;
	for (const ParticleCmd& c : m_particleCmds) {
		if (!c.castsShadow || !c.model || !c.count || !c.partCount)
			continue;
		if (!bound) {
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_particleMeshShadow);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_particleLayout, 0, 1, &f.set, 0, nullptr);
			vkCmdBindVertexBuffers(cmd, 1, 1, &f.instances.buffer, &zero);
			bound = true;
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
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_particleLayout, 1, 1, &part.texture, 0, nullptr);
			vkCmdPushConstants(cmd, m_particleLayout, stages, 0, sizeof(push), &push);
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
		f.shadow.destroy(m_dev);
	}
	destroyPipelines();
	destroyShadowPipelines();
	m_shadowTarget = {};
	for (VkPipelineLayout l : { m_lineLayout, m_meshLayout, m_particleLayout })
		if (l) vkDestroyPipelineLayout(m_dev.device, l, nullptr);
	m_lineLayout = m_meshLayout = m_particleLayout = VK_NULL_HANDLE;
	if (m_sampler) vkDestroySampler(m_dev.device, m_sampler, nullptr);
	if (m_frameLayout) vkDestroyDescriptorSetLayout(m_dev.device, m_frameLayout, nullptr);
	if (m_texLayout) vkDestroyDescriptorSetLayout(m_dev.device, m_texLayout, nullptr);
	if (m_pool) vkDestroyDescriptorPool(m_dev.device, m_pool, nullptr);
	m_dev = vk::Device{};
}

} // namespace fx
