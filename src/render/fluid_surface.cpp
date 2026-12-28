#include "render/fluid_surface.h"

#include "fluid_sfxpkg.h"
#include "render/gpu_particles.h"

#include <sfx/vk.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <optional>

namespace fx {

namespace {

struct FluidFrame {
	glm::mat4 view;
	glm::vec4 proj, size, light, sky, tiles;
};
struct FluidPush {
	glm::vec4 tint, ball;
};

/// A ball's radius over its sprite's size. The sprite is cut to a soft dot
/// that looks about this large.
constexpr float kBallRadius = 0.38f;
/// How far the depth is blurred, in ball radii, at no and at full smoothing.
constexpr float kBlurLeast = 0.15f, kBlurMost = 2.6f;
/// The blurs, wide to narrow: the narrow ones clean up what the wide ones'
/// two separate directions leave. Even in number of draws, so that the last
/// one ends where the first one started.
constexpr float kBlurs[] = { 1.f, 0.7f, 0.35f };
/// How far the sums are blurred, in ball radii.
constexpr float kSoften = 0.65f;
/// Tiles along the longer side of the picture. A rectangle for each row of
/// them is drawn and not one for each tile: thousands of corners in every
/// pass cost what the empty pixels had.
constexpr uint32_t kTiles = 64;

constexpr VkFormat kSumFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr VkFormat kMapFormat = VK_FORMAT_R32G32_SFLOAT;
constexpr VkFormat kBackdropFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kTileFormat = VK_FORMAT_R8_UNORM;

const sfx::vk::VertexBinding kBindings[1] = { { uint32_t(GpuParticles::kInstanceSize), VK_VERTEX_INPUT_RATE_INSTANCE } };
const sfx::vk::VertexAttribute kAttributes[4] = {
	{ "PARTICLE", 0, 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 1, 0, 16, VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 2, 0, 32, VK_FORMAT_R32G32B32A32_SFLOAT },
	{ "PARTICLE", 3, 0, 48, VK_FORMAT_R32G32B32A32_SFLOAT },
};

constexpr VkPipelineStageFlags kDepthTests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
	| VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
/// Who samples the targets: the vertex shader looks at the tiles.
constexpr VkPipelineStageFlags kReads = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;

void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
	VkPipelineStageFlags srcStage, VkAccessFlags src, VkPipelineStageFlags dstStage, VkAccessFlags dst)
{
	VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
	b.srcAccessMask = src;
	b.dstAccessMask = dst;
	b.oldLayout = from;
	b.newLayout = to;
	b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = image;
	b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

} // namespace

FluidSurface::FluidSurface() = default;
FluidSurface::~FluidSurface() { shutdown(); }

bool FluidSurface::init(vk::Context& ctx, std::string& error)
{
	m_ctx = &ctx;
	m_dev = ctx.device();
	auto fail = [&](const std::string& why) {
		error = "fluid surface: " + why;
		shutdown();
		return false;
	};

	std::string packageError;
	std::optional<sfx::Package> package = sfx::Package::fromMemory(
		std::span(reinterpret_cast<const std::byte*>(fluid_sfxpkg), fluid_sfxpkg_size), &packageError);
	if (!package) return fail(packageError);
	m_fx = std::make_unique<sfx::vk::Effect>(m_dev.device, std::move(*package));
	const sfx::PassRec* surface = m_fx->pass("surface");
	const sfx::vk::PassLayout* layout = surface ? m_fx->layout(*surface) : nullptr;
	const VkDescriptorSetLayout setLayout = m_fx->setLayout(0);
	if (!layout || !setLayout || layout->pushSize < sizeof(FluidPush)) return fail("package layouts: " + m_fx->error());
	m_layout = layout->pipelineLayout;
	m_pushStages = layout->pushStages;

	if (!createPasses(error)) return fail(error);
	auto pipeline = [&](const char* name, VkRenderPass pass, uint32_t targets, bool blend) {
		const sfx::PassRec* rec = m_fx->pass(name);
		if (!rec) return VkPipeline(VK_NULL_HANDLE);
		sfx::StateOverride state;
		if (blend) {
			sfx::BlendTarget add;
			add.enable = 1;
			add.srcColor = add.dstColor = add.srcAlpha = add.dstAlpha = sfx::BlendFactor::One;
			for (uint32_t i = 0; i < targets; ++i) state.targets[i] = add;
		}
		const VkFormat formats[kThicknessTargets]{};	// the render pass says
		sfx::vk::PipelineDesc desc;
		desc.colorFormats = std::span(formats, targets);
		desc.renderPass = pass;
		desc.vertexBindings = kBindings;
		desc.vertexAttributes = kAttributes;
		desc.override = &state;
		return m_fx->graphicsPipeline(*rec, desc);
	};
	m_tile = pipeline("tiles", m_tilePass, 1, false);
	m_thickness = pipeline("thickness", m_thicknessPass, kThicknessTargets, true);
	m_depth = pipeline("depth", m_depthPass, 1, false);
	m_smooth = pipeline("smooth", m_smoothPass[0], 1, false);
	m_soften = pipeline("soften", m_softenPass[0], kThicknessTargets, false);
	if (!m_tile || !m_thickness || !m_depth || !m_smooth || !m_soften) return fail("pipelines: " + m_fx->error());

	VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	bool ok = vkCreateSampler(m_dev.device, &sci, nullptr, &m_nearest) == VK_SUCCESS;
	sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
	ok = ok && vkCreateSampler(m_dev.device, &sci, nullptr, &m_linear) == VK_SUCCESS;

	constexpr uint32_t sets = vk::Context::kFramesInFlight * kSetCount;
	const VkDescriptorPoolSize sizes[] = {
		{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sets },
		{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sets * 6 },
	};
	VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	dpci.maxSets = sets;
	dpci.poolSizeCount = uint32_t(std::size(sizes));
	dpci.pPoolSizes = sizes;
	ok = ok && vkCreateDescriptorPool(m_dev.device, &dpci, nullptr, &m_pool) == VK_SUCCESS;
	for (uint32_t f = 0; ok && f < vk::Context::kFramesInFlight; ++f) {
		ok = m_frames[f].create(m_dev, sizeof(FluidFrame), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true);
		const VkDescriptorSetLayout layouts[kSetCount] = { setLayout, setLayout };
		VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
		ai.descriptorPool = m_pool;
		ai.descriptorSetCount = kSetCount;
		ai.pSetLayouts = layouts;
		ok = ok && vkAllocateDescriptorSets(m_dev.device, &ai, m_sets[f]) == VK_SUCCESS;
	}
	return ok || fail("out of memory");
}

void FluidSurface::shutdown()
{
	if (!m_dev.device) return;
	m_ctx->waitIdle();
	destroyTargets();
	const VkDevice dev = m_dev.device;
	for (vk::Buffer& b : m_frames) b.destroy(m_dev);
	if (m_pool) vkDestroyDescriptorPool(dev, m_pool, nullptr);
	for (VkSampler* s : { &m_nearest, &m_linear }) {
		if (*s) vkDestroySampler(dev, *s, nullptr);
		*s = VK_NULL_HANDLE;
	}
	m_fx.reset();	// the pipelines, before their passes
	for (VkRenderPass* p : { &m_tilePass, &m_thicknessPass, &m_depthPass, &m_smoothPass[0], &m_smoothPass[1], &m_softenPass[0], &m_softenPass[1] }) {
		if (*p) vkDestroyRenderPass(dev, *p, nullptr);
		*p = VK_NULL_HANDLE;
	}
	m_pool = VK_NULL_HANDLE;
	m_layout = VK_NULL_HANDLE;
	m_tile = m_thickness = m_depth = m_smooth = m_soften = VK_NULL_HANDLE;
	m_dev = vk::Device{};
	m_ctx = nullptr;
}

bool FluidSurface::createPasses(std::string& error)
{
	auto make = [&](uint32_t colors, VkFormat format, bool keep, bool depth, bool firstDepth, VkRenderPass& out) {
		VkAttachmentDescription att[kThicknessTargets + 1]{};
		VkAttachmentReference refs[kThicknessTargets]{};
		for (uint32_t i = 0; i < colors; ++i) {
			att[i].format = format;
			att[i].samples = VK_SAMPLE_COUNT_1_BIT;
			att[i].loadOp = keep ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
			att[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			att[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			att[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			att[i].initialLayout = keep ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
			att[i].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			refs[i] = { i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
		}
		VkAttachmentDescription& d = att[colors];
		d.format = m_ctx->depthFormat();
		d.samples = VK_SAMPLE_COUNT_1_BIT;
		d.loadOp = firstDepth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		d.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		d.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		d.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		d.initialLayout = firstDepth ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		// the last one to write it leaves it for soften to read
		d.finalLayout = firstDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		const VkAttachmentReference depthRef{ colors, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
		VkSubpassDescription sub{};
		sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		sub.colorAttachmentCount = colors;
		sub.pColorAttachments = refs;
		sub.pDepthStencilAttachment = depth ? &depthRef : nullptr;
		VkSubpassDependency deps[2]{};
		// after whoever read or wrote these targets last, the frame before included
		deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
		deps[0].dstSubpass = 0;
		deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | kReads | kDepthTests;
		deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | kDepthTests;
		deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
			| VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
		deps[1].srcSubpass = 0;
		deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
		deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		deps[1].dstStageMask = kReads;
		deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		VkRenderPassCreateInfo ci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
		ci.attachmentCount = colors + (depth ? 1 : 0);
		ci.pAttachments = att;
		ci.subpassCount = 1;
		ci.pSubpasses = &sub;
		ci.dependencyCount = 2;
		ci.pDependencies = deps;
		return vkCreateRenderPass(m_dev.device, &ci, nullptr, &out) == VK_SUCCESS;
	};
	if (make(1, kTileFormat, false, false, false, m_tilePass)
		&& make(kThicknessTargets, kSumFormat, false, true, true, m_thicknessPass)
		&& make(1, kMapFormat, false, true, false, m_depthPass)
		&& make(1, kMapFormat, false, false, false, m_smoothPass[0])
		&& make(1, kMapFormat, true, false, false, m_smoothPass[1])
		&& make(kThicknessTargets, kSumFormat, false, false, false, m_softenPass[0])
		&& make(kThicknessTargets, kSumFormat, true, false, false, m_softenPass[1]))
		return true;
	error = "render passes";
	return false;
}

bool FluidSurface::createImage(Image& out, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
	VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	ici.imageType = VK_IMAGE_TYPE_2D;
	ici.format = format;
	ici.extent = { extent.width, extent.height, 1 };
	ici.mipLevels = 1;
	ici.arrayLayers = 1;
	ici.samples = VK_SAMPLE_COUNT_1_BIT;
	ici.tiling = VK_IMAGE_TILING_OPTIMAL;
	ici.usage = usage;
	if (vkCreateImage(m_dev.device, &ici, nullptr, &out.image) != VK_SUCCESS) return false;
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(m_dev.device, out.image, &req);
	VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = vk::findMemoryType(m_dev, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (vkAllocateMemory(m_dev.device, &mai, nullptr, &out.memory) != VK_SUCCESS) return false;
	vkBindImageMemory(m_dev.device, out.image, out.memory, 0);
	VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	vci.image = out.image;
	vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vci.format = format;
	vci.subresourceRange = { aspect, 0, 1, 0, 1 };
	return vkCreateImageView(m_dev.device, &vci, nullptr, &out.view) == VK_SUCCESS;
}

void FluidSurface::destroyImage(Image& i)
{
	if (i.view) vkDestroyImageView(m_dev.device, i.view, nullptr);
	if (i.image) vkDestroyImage(m_dev.device, i.image, nullptr);
	if (i.memory) vkFreeMemory(m_dev.device, i.memory, nullptr);
	i = {};
}

bool FluidSurface::createTargets(VkExtent2D extent)
{
	m_extent = extent;
	// even: the pixels whose values a shader compares come in twos
	m_tileSize = std::max(((std::max(extent.width, extent.height) + kTiles - 1) / kTiles + 1) & ~1u, 8u);
	m_tiles = { (extent.width + m_tileSize - 1) / m_tileSize, (extent.height + m_tileSize - 1) / m_tileSize };
	constexpr VkImageUsageFlags target = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	constexpr VkImageAspectFlags color = VK_IMAGE_ASPECT_COLOR_BIT;
	for (int i = 0; i < 2; ++i)
		if (!createImage(m_color[i], extent, kSumFormat, target, color) || !createImage(m_look[i], extent, kSumFormat, target, color)
			|| !createImage(m_map[i], extent, kMapFormat, target, color))
			return false;
	if (!createImage(m_solid, extent, m_ctx->depthFormat(), VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
			VK_IMAGE_ASPECT_DEPTH_BIT)
		|| !createImage(m_tileMap, m_tiles, kTileFormat, target, color)
		|| !createImage(m_backdrop, extent, kBackdropFormat, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, color))
		return false;
	auto framebuffer = [&](VkRenderPass pass, std::initializer_list<VkImageView> views, VkExtent2D size, VkFramebuffer& out) {
		VkFramebufferCreateInfo fci{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
		fci.renderPass = pass;
		fci.attachmentCount = uint32_t(views.size());
		fci.pAttachments = views.begin();
		fci.width = size.width;
		fci.height = size.height;
		fci.layers = 1;
		return vkCreateFramebuffer(m_dev.device, &fci, nullptr, &out) == VK_SUCCESS;
	};
	if (!framebuffer(m_tilePass, { m_tileMap.view }, m_tiles, m_tileTarget)
		|| !framebuffer(m_thicknessPass, { m_color[0].view, m_look[0].view, m_solid.view }, extent, m_thicknessTarget)
		|| !framebuffer(m_depthPass, { m_map[0].view, m_solid.view }, extent, m_depthTarget))
		return false;
	for (int i = 0; i < 2; ++i)
		if (!framebuffer(m_smoothPass[0], { m_map[i].view }, extent, m_smoothTarget[i])
			|| !framebuffer(m_softenPass[0], { m_color[i].view, m_look[i].view }, extent, m_softenTarget[i]))
			return false;

	for (uint32_t f = 0; f < vk::Context::kFramesInFlight; ++f)
		for (int s = 0; s < kSetCount; ++s) {
			const VkDescriptorBufferInfo frame{ m_frames[f].buffer, 0, VK_WHOLE_SIZE };
			constexpr VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			const VkDescriptorImageInfo images[6] = {
				{ m_nearest, m_map[s].view, read }, { m_nearest, m_color[s].view, read },
				{ m_nearest, m_look[s].view, read }, { m_linear, m_backdrop.view, read },
				{ m_nearest, m_solid.view, read }, { m_nearest, m_tileMap.view, read } };
			VkWriteDescriptorSet w[3]{};
			w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			w[0].dstSet = m_sets[f][s];
			w[0].descriptorCount = 1;
			w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
			w[0].pBufferInfo = &frame;
			w[1] = w[0];
			w[1].dstBinding = 1;
			w[1].descriptorCount = 5;	// runs on into bindings 2 to 5, which are of a kind
			w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			w[1].pBufferInfo = nullptr;
			w[1].pImageInfo = images;
			w[2] = w[1];
			w[2].dstBinding = 6;	// the vertex shader reads it, so no write runs on into it
			w[2].descriptorCount = 1;
			w[2].pImageInfo = &images[5];
			vkUpdateDescriptorSets(m_dev.device, 3, w, 0, nullptr);
		}
	// The surface shader names the backdrop even where it leaves it unread.
	vk::submitNow(m_dev, [&](VkCommandBuffer cmd) {
		imageBarrier(cmd, m_backdrop.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
	});
	return true;
}

void FluidSurface::destroyTargets()
{
	for (VkFramebuffer* f : { &m_tileTarget, &m_thicknessTarget, &m_depthTarget, &m_smoothTarget[0], &m_smoothTarget[1],
			&m_softenTarget[0], &m_softenTarget[1] }) {
		if (*f) vkDestroyFramebuffer(m_dev.device, *f, nullptr);
		*f = VK_NULL_HANDLE;
	}
	for (Image* i : { &m_color[0], &m_color[1], &m_look[0], &m_look[1], &m_solid, &m_map[0], &m_map[1], &m_backdrop, &m_tileMap }) destroyImage(*i);
	m_extent = {};
}

void FluidSurface::writeFrame(const View& v, bool backdrop)
{
	FluidFrame f;
	f.view = v.view;
	f.proj = glm::vec4(v.proj[0][0], v.proj[1][1], v.proj[2][2], v.proj[3][2]);
	const glm::vec2 size(float(m_extent.width), float(m_extent.height));
	f.size = glm::vec4(size, 1.f / size);
	f.light = glm::vec4(glm::normalize(v.lightDir), 0.f);
	f.sky = glm::vec4(v.background, backdrop ? 1.f : 0.f);
	f.tiles = glm::vec4(float(m_tiles.width), float(m_tiles.height), float(m_tileSize), 0.f);
	std::memcpy(m_frames[m_ctx->frameIndex()].mapped, &f, sizeof(f));
}

// A rectangle for each row of tiles; the shader drops the empty ones.
void FluidSurface::drawRows(VkCommandBuffer cmd) const
{
	vkCmdDraw(cmd, 6 * m_tiles.height, 1, 0, 0);
}

bool FluidSurface::measure(VkCommandBuffer cmd, const View& view, std::span<const Balls> balls,
	const std::function<void(VkCommandBuffer)>& solids)
{
	auto same = [&](VkExtent2D a) { return a.width == view.extent.width && a.height == view.extent.height; };
	if (view.extent.width == 0 || view.extent.height == 0 || same(m_badExtent)) return false;
	if (!same(m_extent)) {
		m_ctx->waitIdle();
		destroyTargets();
		if (!createTargets(view.extent)) {
			destroyTargets();
			m_badExtent = view.extent;	// not tried again until the size changes
			return false;
		}
		m_badExtent = {};
	}
	m_view = view;
	writeFrame(view, false);

	const VkDescriptorSet* sets = m_sets[m_ctx->frameIndex()];
	auto begin = [&](VkRenderPass pass, VkFramebuffer target, VkExtent2D size) {
		VkClearValue clears[kThicknessTargets + 1]{};
		if (pass == m_thicknessPass) clears[kThicknessTargets].depthStencil = { 1.f, 0 };
		VkRenderPassBeginInfo bi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
		bi.renderPass = pass;
		bi.framebuffer = target;
		bi.renderArea = { { 0, 0 }, size };
		bi.clearValueCount = kThicknessTargets + 1;
		bi.pClearValues = clears;
		vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
		const VkViewport vp{ 0.f, 0.f, float(size.width), float(size.height), 0.f, 1.f };
		const VkRect2D all{ { 0, 0 }, size };
		vkCmdSetViewport(cmd, 0, 1, &vp);
		vkCmdSetScissor(cmd, 0, 1, &all);
	};
	auto bind = [&](VkPipeline p, Set set) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &sets[set], 0, nullptr);
	};
	auto drawBalls = [&](VkPipeline p) {
		bind(p, FromFirst);
		for (const Balls& b : balls) {
			if (!b.count || !b.instances) continue;
			const FluidPush push{ b.tint, glm::vec4(kBallRadius, b.stretch, b.emissive, 0.f) };
			vkCmdPushConstants(cmd, m_layout, m_pushStages, 0, sizeof(push), &push);
			const VkDeviceSize zero = 0;
			vkCmdBindVertexBuffers(cmd, 0, 1, &b.instances, &zero);
			vkCmdDraw(cmd, 6, b.count, 0, b.first);
		}
	};

	begin(m_tilePass, m_tileTarget, m_tiles);
	drawBalls(m_tile);
	vkCmdEndRenderPass(cmd);

	begin(m_thicknessPass, m_thicknessTarget, m_extent);
	solids(cmd);
	drawBalls(m_thickness);
	vkCmdEndRenderPass(cmd);

	begin(m_depthPass, m_depthTarget, m_extent);
	drawBalls(m_depth);
	vkCmdEndRenderPass(cmd);

	// The rows leave the rest of a target as it is, and it has to be empty.
	// The first of a pair is, from the balls; the second is cleared when it is
	// first drawn to. Another clear each time would cost more than the rows save.
	auto blur = [&](const VkRenderPass* passes, bool first, const VkFramebuffer* targets, VkPipeline p, float scale, float cracks = 0.f) {
		for (int way = 0; way < 2; ++way) {
			begin(passes[first && way == 0 ? 0 : 1], targets[1 - way], m_extent);
			bind(p, way == 0 ? FromFirst : FromSecond);
			const FluidPush push{ glm::vec4(way == 0 ? 1.f : 0.f, way == 0 ? 0.f : 1.f, scale, float(way)), glm::vec4(cracks, 0.f, 0.f, 0.f) };
			vkCmdPushConstants(cmd, m_layout, m_pushStages, 0, sizeof(push), &push);
			drawRows(cmd);
			vkCmdEndRenderPass(cmd);
		}
	};
	// one body, one blur: the tracks' own, by how many balls they have
	float smoothing = 0.f, count = 0.f;
	for (const Balls& b : balls) {
		smoothing += std::clamp(b.smoothing, 0.f, 1.f) * float(b.count);
		count += float(b.count);
	}
	const float width = glm::mix(kBlurLeast, kBlurMost, count > 0.f ? smoothing / count : 0.f);
	bool first = true;
	for (const float scale : kBlurs) {
		blur(m_smoothPass, first, m_smoothTarget, m_smooth, width * scale);
		first = false;
	}
	blur(m_smoothPass, false, m_smoothTarget, m_smooth, 0.f, 1.f);
	blur(m_softenPass, true, m_softenTarget, m_soften, kSoften);
	return true;
}

void FluidSurface::takeBackdrop(VkCommandBuffer cmd, VkImage image)
{
	constexpr VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	constexpr VkImageLayout from = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	constexpr VkPipelineStageFlags copy = VK_PIPELINE_STAGE_TRANSFER_BIT, sample = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	imageBarrier(cmd, image, read, from, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | sample,
		VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, copy, VK_ACCESS_TRANSFER_READ_BIT);
	imageBarrier(cmd, m_backdrop.image, VK_IMAGE_LAYOUT_UNDEFINED, to, sample, 0, copy, VK_ACCESS_TRANSFER_WRITE_BIT);
	VkImageCopy region{};
	region.srcSubresource = region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	region.extent = { m_extent.width, m_extent.height, 1 };
	vkCmdCopyImage(cmd, image, from, m_backdrop.image, to, 1, &region);
	// the main pass goes on drawing into the image
	imageBarrier(cmd, image, from, read, copy, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | sample,
		VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT);
	imageBarrier(cmd, m_backdrop.image, to, read, copy, VK_ACCESS_TRANSFER_WRITE_BIT, sample, VK_ACCESS_SHADER_READ_BIT);
	writeFrame(m_view, true);	// read when the queue runs, so for all of this frame
}

void FluidSurface::draw(VkCommandBuffer cmd, VkPipeline pipeline) const
{
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1,
		&m_sets[m_ctx->frameIndex()][FromFirst], 0, nullptr);
	drawRows(cmd);
}

VkPipeline FluidSurface::makePipeline(VkRenderPass pass, uint32_t subpass, VkSampleCountFlagBits samples, std::string& error)
{
	const VkFormat formats[1] = { VK_FORMAT_UNDEFINED };
	sfx::vk::PipelineDesc desc;
	desc.colorFormats = formats;
	desc.renderPass = pass;
	desc.subpass = subpass;
	desc.samples = samples;
	const VkPipeline p = m_fx->graphicsPipeline(*m_fx->pass("surface"), desc);
	if (!p) error = "fluid surface: " + m_fx->error();
	return p;
}

} // namespace fx
