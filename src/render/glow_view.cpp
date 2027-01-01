#include "render/glow_view.h"

#include "glow_sfxpkg.h"
#include "render/glow_levels.h"

#include <sfx/vk.h>

#include <iostream>
#include <iterator>
#include <optional>
#include <span>

namespace fx {

namespace {

constexpr VkFormat kFormat = VK_FORMAT_R16G16B16A16_SFLOAT;	// can be drawn to and blended on every device
constexpr VkImageLayout kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

} // namespace

GlowView::GlowView() = default;
GlowView::~GlowView() { shutdown(); }

bool GlowView::start(vk::Context& ctx, const Glow& glow, VkExtent2D extent)
{
	if (!glow.on() || m_failed) return false;
	std::string error;
	if (!m_fx && !init(ctx, error)) {
		std::cerr << "fxforge: " << error << "\n";
		m_failed = true;
		return false;
	}
	m_glow = glow;
	return resize(extent);
}

bool GlowView::init(vk::Context& ctx, std::string& error)
{
	static_assert(kLevels == glow::kMaxLevels);
	m_ctx = &ctx;
	m_dev = ctx.device();
	auto fail = [&](const std::string& why) {
		error = "glow: " + why;
		shutdown();
		return false;
	};

	std::string packageError;
	std::optional<sfx::Package> package = sfx::Package::fromMemory(
		std::span(reinterpret_cast<const std::byte*>(glow_sfxpkg), glow_sfxpkg_size), &packageError);
	if (!package) return fail(packageError);
	m_fx = std::make_unique<sfx::vk::Effect>(m_dev.device, std::move(*package));
	const sfx::PassRec* composite = m_fx->pass("composite");
	const sfx::vk::PassLayout* layout = composite ? m_fx->layout(*composite) : nullptr;
	const VkDescriptorSetLayout setLayout = m_fx->setLayout(0);
	if (!layout || !setLayout || layout->pushSize < sizeof(glow::Push)) return fail("package layouts: " + m_fx->error());
	m_layout = layout->pipelineLayout;
	m_pushStages = layout->pushStages;

	if (!createPasses(error)) return fail(error);
	m_under = pipeline("under", m_scenePass);
	m_bright = pipeline("bright", m_levelPass);
	m_down = pipeline("down", m_levelPass);
	m_up = pipeline("up", m_blendPass);
	if (!m_under || !m_bright || !m_down || !m_up) return fail("pipelines: " + m_fx->error());

	VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
	bool ok = vkCreateSampler(m_dev.device, &sci, nullptr, &m_sampler) == VK_SUCCESS;

	constexpr uint32_t sets = 1 + kLevels + vk::Context::kFramesInFlight;
	const VkDescriptorPoolSize size{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sets * 2 };
	VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	dpci.maxSets = sets;
	dpci.poolSizeCount = 1;
	dpci.pPoolSizes = &size;
	ok = ok && vkCreateDescriptorPool(m_dev.device, &dpci, nullptr, &m_pool) == VK_SUCCESS;
	auto allocate = [&](VkDescriptorSet& set) {
		VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
		ai.descriptorPool = m_pool;
		ai.descriptorSetCount = 1;
		ai.pSetLayouts = &setLayout;
		ok = ok && vkAllocateDescriptorSets(m_dev.device, &ai, &set) == VK_SUCCESS;
	};
	allocate(m_sceneSet);
	for (VkDescriptorSet& s : m_levelSet) allocate(s);
	for (VkDescriptorSet& s : m_underSet) allocate(s);
	return ok || fail("out of memory");
}

void GlowView::shutdown()
{
	if (!m_dev.device) return;
	m_ctx->waitIdle();
	destroyTargets();
	const VkDevice dev = m_dev.device;
	if (m_pool) vkDestroyDescriptorPool(dev, m_pool, nullptr);
	if (m_sampler) vkDestroySampler(dev, m_sampler, nullptr);
	m_fx.reset();	// the pipelines, before their passes
	for (VkRenderPass* p : { &m_scenePass, &m_frontPass, &m_levelPass, &m_blendPass }) {
		if (*p) vkDestroyRenderPass(dev, *p, nullptr);
		*p = VK_NULL_HANDLE;
	}
	m_pool = VK_NULL_HANDLE;
	m_sampler = VK_NULL_HANDLE;
	m_layout = VK_NULL_HANDLE;
	m_under = m_bright = m_down = m_up = VK_NULL_HANDLE;
	m_composite.clear();
	m_badExtent = {};
	m_dev = vk::Device{};
	m_ctx = nullptr;
}

VkPipeline GlowView::pipeline(const char* name, VkRenderPass pass)
{
	const sfx::PassRec* rec = m_fx->pass(name);
	if (!rec) return VK_NULL_HANDLE;
	const VkFormat formats[1] = { VK_FORMAT_UNDEFINED };	// the render pass says
	sfx::vk::PipelineDesc desc;
	desc.colorFormats = formats;
	desc.renderPass = pass;
	return m_fx->graphicsPipeline(*rec, desc);
}

bool GlowView::createPasses(std::string& error)
{
	auto make = [&](VkAttachmentLoadOp load, bool depth, VkRenderPass& out) {
		const bool keep = load == VK_ATTACHMENT_LOAD_OP_LOAD;
		VkAttachmentDescription att[2]{};
		att[0].format = kFormat;
		att[0].samples = VK_SAMPLE_COUNT_1_BIT;
		att[0].loadOp = load;
		att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		att[0].initialLayout = keep ? kRead : VK_IMAGE_LAYOUT_UNDEFINED;
		att[0].finalLayout = kRead;
		att[1].format = m_ctx->depthFormat();
		att[1].samples = VK_SAMPLE_COUNT_1_BIT;
		att[1].loadOp = keep ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
		att[1].storeOp = keep ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;	// for m_frontPass
		att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		att[1].initialLayout = keep ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
		att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		const VkAttachmentReference color{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
		const VkAttachmentReference depthRef{ 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
		VkSubpassDescription sub{};
		sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		sub.colorAttachmentCount = 1;
		sub.pColorAttachments = &color;
		sub.pDepthStencilAttachment = depth ? &depthRef : nullptr;
		VkSubpassDependency deps[2]{};
		// after whoever read or wrote these pictures last, the frame before
		// included, and after what the pass itself samples was drawn
		deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
		deps[0].dstSubpass = 0;
		deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
			| VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
			| VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
			| VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
		deps[1].srcSubpass = 0;
		deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
		deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		VkRenderPassCreateInfo ci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
		ci.attachmentCount = depth ? 2 : 1;
		ci.pAttachments = att;
		ci.subpassCount = 1;
		ci.pSubpasses = &sub;
		ci.dependencyCount = 2;
		ci.pDependencies = deps;
		return vkCreateRenderPass(m_dev.device, &ci, nullptr, &out) == VK_SUCCESS;
	};
	if (make(VK_ATTACHMENT_LOAD_OP_CLEAR, true, m_scenePass) && make(VK_ATTACHMENT_LOAD_OP_LOAD, true, m_frontPass)
		&& make(VK_ATTACHMENT_LOAD_OP_DONT_CARE, false, m_levelPass) && make(VK_ATTACHMENT_LOAD_OP_LOAD, false, m_blendPass))
		return true;
	error = "render passes";
	return false;
}

bool GlowView::createImage(Image& out, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect)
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

void GlowView::destroyImage(Image& i)
{
	if (i.view) vkDestroyImageView(m_dev.device, i.view, nullptr);
	if (i.image) vkDestroyImage(m_dev.device, i.image, nullptr);
	if (i.memory) vkFreeMemory(m_dev.device, i.memory, nullptr);
	i = {};
}

void GlowView::writeSet(VkDescriptorSet set, VkImageView image, VkImageView glow)
{
	const VkDescriptorImageInfo images[2] = { { m_sampler, image, kRead }, { m_sampler, glow, kRead } };
	VkWriteDescriptorSet w{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
	w.dstSet = set;
	w.descriptorCount = 2;	// runs on into binding 1, which is of the same kind
	w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	w.pImageInfo = images;
	vkUpdateDescriptorSets(m_dev.device, 1, &w, 0, nullptr);
}

bool GlowView::createTargets(VkExtent2D extent)
{
	m_extent = extent;
	constexpr VkImageUsageFlags target = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	if (!createImage(m_scene, extent, kFormat, target | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT)	// a liquid copies it
		|| !createImage(m_depth, extent, m_ctx->depthFormat(), VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT))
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
	if (!framebuffer(m_scenePass, { m_scene.view, m_depth.view }, extent, m_sceneTarget)) return false;
	const glow::Levels levels = glow::levelsFor(extent.width, extent.height, 0.f);	// the sizes, for any radius
	m_levels = levels.count;
	for (int i = 0; i < m_levels; ++i) {
		const VkExtent2D size{ levels.level[i].width, levels.level[i].height };
		if (!createImage(m_level[i], size, kFormat, target, VK_IMAGE_ASPECT_COLOR_BIT)
			|| !framebuffer(m_levelPass, { m_level[i].view }, size, m_levelTarget[i]))
			return false;
		writeSet(m_levelSet[i], m_level[i].view, m_level[i].view);
	}
	writeSet(m_sceneSet, m_scene.view, m_level[0].view);
	return true;
}

void GlowView::destroyTargets()
{
	auto destroy = [&](VkFramebuffer& f) {
		if (f) vkDestroyFramebuffer(m_dev.device, f, nullptr);
		f = VK_NULL_HANDLE;
	};
	destroy(m_sceneTarget);
	for (VkFramebuffer& f : m_levelTarget) destroy(f);
	destroyImage(m_scene);
	destroyImage(m_depth);
	for (Image& i : m_level) destroyImage(i);
	m_extent = {};
	m_levels = 0;
}

bool GlowView::resize(VkExtent2D extent)
{
	auto same = [&](VkExtent2D a) { return a.width == extent.width && a.height == extent.height; };
	if (extent.width == 0 || extent.height == 0 || same(m_badExtent)) return false;
	if (same(m_extent)) return true;
	m_ctx->waitIdle();
	destroyTargets();
	if (createTargets(extent)) {
		m_badExtent = {};
		return true;
	}
	destroyTargets();
	m_badExtent = extent;	// not tried again until the size changes
	return false;
}

void GlowView::draw(VkCommandBuffer cmd, Renderer3D& scene, VkImageView under, const glm::vec3& background)
{
	auto begin = [&](VkRenderPass pass, VkFramebuffer target, VkExtent2D size) {
		VkClearValue clears[2]{};
		clears[0].color = { { background.r, background.g, background.b, 1.f } };
		clears[1].depthStencil = { 1.f, 0 };
		VkRenderPassBeginInfo bi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
		bi.renderPass = pass;
		bi.framebuffer = target;
		bi.renderArea = { { 0, 0 }, size };
		bi.clearValueCount = 2;
		bi.pClearValues = clears;
		vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
		const VkViewport vp{ 0.f, 0.f, float(size.width), float(size.height), 0.f, 1.f };
		const VkRect2D all{ { 0, 0 }, size };
		vkCmdSetViewport(cmd, 0, 1, &vp);
		vkCmdSetScissor(cmd, 0, 1, &all);
	};
	auto fill = [&](VkPipeline p, VkDescriptorSet set, const glow::Push& push) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &set, 0, nullptr);
		vkCmdPushConstants(cmd, m_layout, m_pushStages, 0, sizeof(push), &push);
		vkCmdDraw(cmd, 3, 1, 0, 0);
	};

	const VkRect2D all{ { 0, 0 }, m_extent };
	begin(m_scenePass, m_sceneTarget, m_extent);
	if (under) {
		const VkDescriptorSet set = m_underSet[m_ctx->frameIndex()];
		writeSet(set, under, under);
		fill(m_under, set, { { 0.f, 0.f, float(m_extent.width), float(m_extent.height) }, glm::vec4(0.f) });
	}
	scene.recordBehind(cmd, all, nullptr);
	if (scene.wantsBackdrop()) {
		vkCmdEndRenderPass(cmd);
		scene.takeBackdrop(cmd, m_scene.image);
		begin(m_frontPass, m_sceneTarget, m_extent);
		scene.recordFront(cmd, all);
	}
	vkCmdEndRenderPass(cmd);

	const glow::Levels levels = glow::levelsFor(m_extent.width, m_extent.height, m_glow.radius);
	auto level = [&](VkRenderPass pass, int to, VkPipeline p, VkDescriptorSet from, const glow::Push& push) {
		begin(pass, m_levelTarget[to], { levels.level[to].width, levels.level[to].height });
		fill(p, from, push);
		vkCmdEndRenderPass(cmd);
	};
	level(m_levelPass, 0, m_bright, m_sceneSet, glow::brightPush(levels, m_glow));
	for (int i = 1; i < m_levels; ++i) level(m_levelPass, i, m_down, m_levelSet[i - 1], glow::downPush(levels, i));
	for (int i = m_levels - 2; i >= 0; --i) level(m_blendPass, i, m_up, m_levelSet[i + 1], glow::upPush(levels, i));
}

void GlowView::composite(VkCommandBuffer cmd, VkRenderPass pass, const VkRect2D& rect)
{
	auto [it, fresh] = m_composite.try_emplace(pass, VK_NULL_HANDLE);
	if (fresh) {
		it->second = pipeline("composite", pass);
		if (!it->second) std::cerr << "fxforge: glow: " << m_fx->error() << "\n";
	}
	if (!it->second) return;
	const glm::vec4 area{ float(rect.offset.x), float(rect.offset.y), float(rect.extent.width), float(rect.extent.height) };
	const VkViewport vp{ area.x, area.y, area.z, area.w, 0.f, 1.f };
	vkCmdSetViewport(cmd, 0, 1, &vp);
	vkCmdSetScissor(cmd, 0, 1, &rect);
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, it->second);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &m_sceneSet, 0, nullptr);
	const glow::Push push = glow::compositePush(area, m_glow);
	vkCmdPushConstants(cmd, m_layout, m_pushStages, 0, sizeof(push), &push);
	vkCmdDraw(cmd, 3, 1, 0, 0);
}

} // namespace fx
