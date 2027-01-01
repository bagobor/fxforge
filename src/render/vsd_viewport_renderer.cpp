#include "render/vsd_viewport_renderer.h"

#include <vsd/device.hpp>
#include <vsd/model_builder.hpp>
#include <vsd/renderer.hpp>

#include <algorithm>
#include <cmath>
#include <cassert>
#include <exception>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>

#include "blit_sfxpkg.h"
#include "render/glow_view.h"

#include <sfx/vk.h>

namespace fx {

namespace {

constexpr uint32_t kFrames = vk::Context::kFramesInFlight;
static_assert(kFrames == vsd::Renderer::kFramesInFlight,
	"recordFrame() is called once per window frame, so both must keep as many frames in flight");

const glm::vec3 kGroundColor(0.03f);
/// Half the ground plane's side, as the classic grid.
constexpr float kGroundHalf = 10.f;
/// The key light sits this far from the camera's target, towards Renderer3D's light.
constexpr float kLightDistance = 14.f;
const glm::vec3 kLightDir = glm::normalize(glm::vec3(0.4f, 1.f, 0.6f));

glm::vec3 toLinear(const glm::vec3& c)
{
	return glm::pow(glm::max(c, glm::vec3(0.f)), glm::vec3(2.2f));
}

/// The HDR colour vsd's tonemap (Reinhard, x / (x + 1)) shows as the display
/// colour `c`, so a sky cleared to it looks like the classic background.
/// Kept below white, which no finite colour reaches.
glm::vec3 untonemapped(const glm::vec3& c)
{
	const glm::vec3 l = glm::min(toLinear(c), glm::vec3(0.95f));
	return l / (glm::vec3(1.f) - l);
}

/// Whether a decoded image can go to vsd: an image the loader could not read
/// is kept empty, which vsd refuses.
bool usableImage(const ModelImage& img)
{
	return img.width > 0 && img.height > 0 && img.rgba.size() >= size_t(img.width) * size_t(img.height) * 4;
}

/// One part's vsd material: the glTF base colour (linear) times the tint
/// (picked on screen); glass is smooth and see-through, frosted by `frost`.
vsd::Material material(const glm::vec4& base, const glm::vec4& tint, float glass, float frost)
{
	vsd::Material m;
	m.color = glm::vec3(base) * toLinear(glm::vec3(tint));
	m.metallic = 0.f;
	m.roughness = glass > 0.f ? 0.08f : 0.55f;
	m.transparency = glass;
	m.blur = glass > 0.f ? frost : 0.f;
	return m;
}

/// Hides an object: vsd keeps every object of a scene until it is rebuilt.
/// Collapsed to a point far below the ground, so vsd's culling drops it from
/// the camera's and the light's passes (at the origin it would still draw).
const glm::mat4 kHidden = [] {
	glm::mat4 m(0.f);
	m[3] = glm::vec4(0.f, -1.0e6f, 0.f, 1.f);
	return m;
}();

class VsdViewportRenderer final : public ViewportRenderer {
public:
	// shutdown() releases the GPU objects while the device is still there.
	~VsdViewportRenderer() override { assert(!m_blitEffect && "VsdViewportRenderer::shutdown() was not called"); }
	const char* name() const override { return "vsd"; }
	bool init(vk::Context& ctx, std::string& error) override;
	void shutdown() override;
	bool reloadShaders(const sfx::Package& package, std::string& error) override { return m_r3d.reloadShaders(package, error); }
	void prepare(const ViewportFrame& frame) override;
	void record(VkCommandBuffer cmd) override;
	bool solvesParticles() const override { return m_r3d.solvesParticles(); }
	size_t drawCalls() const override { return m_r3d.drawCalls() + (m_renderer ? m_vsdDraws : 0); }

private:
	/// One mesh node of one track, as an object of the vsd scene.
	struct Slot {
		std::weak_ptr<const Model> model;
		int mesh = -1;
		uint32_t object = 0;					///< index into the scene's objects
		std::vector<glm::vec4> bases;			///< per part: the material's base colour
		std::vector<uint32_t> materials;		///< per part: index into the scene's materials
		glm::vec4 tint{ -1.f };					///< last applied
		float glass = 0.f;						///< transparency: fixed at build
		float frost = -1.f;						///< last applied
		float glow = 0.f;						///< glass emissive: baked into the mesh
		glm::vec3 glowTint{ 1.f };				///< the tint the glow was baked with
		bool hidden = false;
	};
	/// The emissive strength vsd draws `md` with: glass only, as other
	/// emissive meshes are Renderer3D's.
	static float glowOf(const MeshDraw& md) { return md.glass > 0.f && md.emissive > 0.f ? md.emissive : 0.f; }
	/// The tint a glow is baked with: none without one, so tinting glass
	/// that does not glow needs no new mesh.
	static glm::vec3 glowTintOf(const MeshDraw& md) { return glowOf(md) > 0.f ? glm::vec3(md.tint) : glm::vec3(1.f); }
	/// Whether a slot built for `s` can draw `md` as it is: vsd cannot change
	/// a material's transparency, frost on or off changes its passes, and the
	/// glow (tinted) lives in the mesh's texture sets.
	static bool sameGlass(const Slot& s, const MeshDraw& md)
	{
		return s.glass == md.glass && (s.glass > 0.f && s.frost > 0.f) == (md.glass > 0.f && md.frost > 0.f)
			&& s.glow == glowOf(md) && s.glowTint == glowTintOf(md);
	}
	using SlotKey = std::pair<uint32_t, int>;	///< track id, node

	struct Target {
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView srgb = VK_NULL_HANDLE;	///< what vsd renders through
		VkImageView unorm = VK_NULL_HANDLE;	///< what the blit samples and effects draw in: the sRGB bytes as they are
		VkDescriptorSet set = VK_NULL_HANDLE;
		VkImage depth = VK_NULL_HANDLE;	///< the effects pass's
		VkDeviceMemory depthMemory = VK_NULL_HANDLE;
		VkImageView depthView = VK_NULL_HANDLE;
		VkFramebuffer effects = VK_NULL_HANDLE;	///< unorm + depth
	};

	bool createBlit(std::string& error);
	/// The pass Renderer3D draws effects in, after vsd's frame: on the
	/// target's UNORM view, so in display colours as in the window, with a
	/// depth buffer of its own.
	bool createEffectsPass(std::string& error);
	bool createTargets(VkExtent2D extent);
	void destroyTargets();
	/// A scene with `wanted` placed as this frame has them and `preload`
	/// hidden, keeping the slots of models still loaded. Swaps the scene of
	/// the current renderer when there is one.
	bool build(const std::map<SlotKey, const MeshDraw*>& wanted, const std::map<SlotKey, const MeshDraw*>& preload,
		VkExtent2D extent);
	/// Points Renderer3D at the effects pass and vsd's shadow hook at
	/// Renderer3D's casters.
	bool hook();
	/// The mesh as a vsd model. Glass (`glass` > 0, frosted by `frost`) is
	/// baked into its parts' materials, as vsd fixes transparency when it
	/// builds a scene, and `glow` > 0 makes them emissive as Renderer3D draws
	/// an emissive mesh (glTF emissive + base colour * glow). Both live in the
	/// model because an object given one material of its own loses the
	/// model's texture sets, which hold the emissive.
	std::shared_ptr<const vsd::GltfModel> vsdMesh(const std::shared_ptr<const Model>& model, int mesh,
		float glass, float frost, float glow, const glm::vec3& glowTint);
	bool drawnByVsd(const MeshDraw& md, const MeshNodeDraw& nd);
	bool opaqueImage(const std::shared_ptr<const Model>& model, int image);
	/// Renderer3D straight into the window, as the classic backend: what is
	/// left when vsd could not build.
	void fallBack();
	/// Where Renderer3D draws this frame: `pass`, or for a glowing effect GlowView's.
	Renderer3DTarget sceneTarget(VkRenderPass pass) const;
	vsd::Config config() const;

	vk::Context* m_ctx = nullptr;
	Renderer3D m_r3d;
	std::unique_ptr<vsd::Device> m_device;
	std::unique_ptr<vsd::Renderer> m_renderer;
	bool m_failed = false;	///< the last build failed: Renderer3D draws into the window
	/// Whether the renderer's scene has glass, and frosted glass: its passes.
	bool m_transparent = false, m_frosted = false;

	std::map<SlotKey, Slot> m_slots;
	std::map<std::tuple<const Model*, int, float, float, float, float, float, float>, std::pair<std::weak_ptr<const Model>, std::shared_ptr<const vsd::GltfModel>>> m_meshes;
	/// Meshes vsd refused to build: Renderer3D's.
	std::map<std::pair<const Model*, int>, std::weak_ptr<const Model>> m_refused;
	/// (model, image) -> whether every texel is opaque.
	std::map<std::pair<const Model*, int>, std::pair<std::weak_ptr<const Model>, bool>> m_opaqueImages;
	bool m_groundShown = false;

	Target m_targets[kFrames];
	VkExtent2D m_extent{ 0, 0 };
	VkExtent2D m_badExtent{ 0, 0 };	///< targets of this size could not be made: not retried every frame
	VkFormat m_depthFormat = VK_FORMAT_D32_SFLOAT;	///< the effects pass's, as the window's
	std::unique_ptr<sfx::vk::Effect> m_blitEffect;	///< blit.slang's package; owns the three below
	VkDescriptorSetLayout m_blitSetLayout = VK_NULL_HANDLE;
	VkPipelineLayout m_blitLayout = VK_NULL_HANDLE, m_fxaaLayout = VK_NULL_HANDLE;
	VkPipeline m_blit = VK_NULL_HANDLE, m_fxaa = VK_NULL_HANDLE;	///< a plain copy, and one with FXAA
	VkRenderPass m_effectsPass = VK_NULL_HANDLE;
	VkRenderPass m_effectsFrontPass = VK_NULL_HANDLE;	///< goes on where m_effectsPass ended, for liquids
	VkDescriptorPool m_blitPool = VK_NULL_HANDLE;
	VkSampler m_sampler = VK_NULL_HANDLE;

	// this frame
	VkRect2D m_rect{};
	glm::vec3 m_background{ 0.f };
	bool m_fxaaOn = false;	///< this frame's ViewportFrame::fxaa
	bool m_drawn = false;	///< prepare() recorded a vsd frame into m_targets[m_frame]
	bool m_direct = false;	///< prepare() set Renderer3D up to draw into the window
	GlowView m_glow;
	bool m_glowing = false;	///< this frame
	uint32_t m_frame = 0;
	size_t m_vsdDraws = 0;
};

vsd::Config VsdViewportRenderer::config() const
{
	vsd::Config c;
	c.ui = false;
	c.dynamicObjects = true;
	c.lightMarkers = false;
	c.lightCount = 1;
	c.shadowLightCount = 1;
	c.refraction = true;	// frosted glass blurs what is seen through it (vsd only pays for it with frost)
	c.noDof = true;
	c.shadowSize = 1024;
	c.shadowFar = 100.f;
	c.ambientIntensity = 0.35f;
	return c;
}

bool VsdViewportRenderer::init(vk::Context& ctx, std::string& error)
{
	m_ctx = &ctx;
	m_depthFormat = ctx.depthFormat();	// one the device can render depth in
	if (!m_r3d.init(ctx, error))
		return false;
	if (!createBlit(error) || !createEffectsPass(error))
		return false;
	try {
		vsd::ExternalDevice external;
		external.instance = ctx.instance();
		external.physicalDevice = ctx.device().physical;
		external.device = ctx.device().device;
		external.queueFamily = ctx.device().queueFamily;
		external.queue = ctx.device().queue;
		external.enabledFeatures = ctx.enabledFeatures();
		external.multiviewEnabled = ctx.multiviewEnabled();
		m_device = std::make_unique<vsd::Device>(external);
	} catch (const std::exception& e) {
		error = std::string("vsd-render: ") + e.what();
		return false;
	}
	// Build once now, so a missing shader or feature shows at start-up rather
	// than as an empty viewport.
	if (!build({}, {}, { 64, 64 })) {
		error = "vsd-render could not build its renderer (see above)";
		return false;
	}
	return true;
}

bool VsdViewportRenderer::createBlit(std::string& error)
{
	const VkDevice dev = m_ctx->device().device;
	std::string packageError;
	std::optional<sfx::Package> package = sfx::Package::fromMemory(
		std::span(reinterpret_cast<const std::byte*>(blit_sfxpkg), blit_sfxpkg_size), &packageError);
	if (!package) {
		error = "blit shader package: " + packageError;
		return false;
	}
	m_blitEffect = std::make_unique<sfx::vk::Effect>(dev, std::move(*package));
	const sfx::PassRec* pass = m_blitEffect->pass("blit");
	const sfx::vk::PassLayout* layout = pass ? m_blitEffect->layout(*pass) : nullptr;
	m_blitSetLayout = m_blitEffect->setLayout(0);
	if (!layout || !m_blitSetLayout) {
		error = "blit layouts: " + m_blitEffect->error();
		return false;
	}
	m_blitLayout = layout->pipelineLayout;

	VkDescriptorPoolSize size{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFrames };
	VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	dpci.maxSets = kFrames;
	dpci.poolSizeCount = 1;
	dpci.pPoolSizes = &size;
	if (vkCreateDescriptorPool(dev, &dpci, nullptr, &m_blitPool) != VK_SUCCESS) {
		error = "blit descriptor pool";
		return false;
	}
	for (Target& t : m_targets) {
		VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
		ai.descriptorPool = m_blitPool;
		ai.descriptorSetCount = 1;
		ai.pSetLayouts = &m_blitSetLayout;
		if (vkAllocateDescriptorSets(dev, &ai, &t.set) != VK_SUCCESS) {
			error = "blit descriptor set";
			return false;
		}
	}

	VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	// linear: FXAA reads between texels (the plain copy reads their centres)
	sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
	sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if (vkCreateSampler(dev, &sci, nullptr, &m_sampler) != VK_SUCCESS) {
		error = "blit sampler";
		return false;
	}

	const VkFormat color[1] = { VK_FORMAT_UNDEFINED };	// the window's render pass says
	sfx::vk::PipelineDesc desc;
	desc.colorFormats = color;
	desc.renderPass = m_ctx->renderPass();
	m_blit = m_blitEffect->graphicsPipeline(*pass, desc);
	if (!m_blit) {
		error = "blit pipeline: " + m_blitEffect->error();
		return false;
	}
	const sfx::PassRec* fxaa = m_blitEffect->pass("blit_fxaa");
	const sfx::vk::PassLayout* fxaaLayout = fxaa ? m_blitEffect->layout(*fxaa) : nullptr;
	m_fxaa = fxaa && fxaaLayout ? m_blitEffect->graphicsPipeline(*fxaa, desc) : VK_NULL_HANDLE;
	if (!m_fxaa) {
		error = "blit FXAA pipeline: " + m_blitEffect->error();
		return false;
	}
	m_fxaaLayout = fxaaLayout->pipelineLayout;
	return true;
}

bool VsdViewportRenderer::createEffectsPass(std::string& error)
{
	VkAttachmentDescription att[2]{};
	att[0].format = VK_FORMAT_R8G8B8A8_UNORM;
	att[0].samples = VK_SAMPLE_COUNT_1_BIT;
	att[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;	// vsd's frame
	att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[0].initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;	// vsd's final layout
	att[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	att[1].format = m_depthFormat;
	att[1].samples = VK_SAMPLE_COUNT_1_BIT;
	att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	att[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;	// for m_effectsFrontPass
	att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	VkAttachmentReference color{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkAttachmentReference depth{ 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
	VkSubpassDescription sub{};
	sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	sub.colorAttachmentCount = 1;
	sub.pColorAttachments = &color;
	sub.pDepthStencilAttachment = &depth;
	VkSubpassDependency deps[2]{};
	// after vsd's writes to the image (and the last use of the depth buffer)
	deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	deps[0].dstSubpass = 0;
	deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
		| VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
		| VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
		| VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	// before the window pass samples it
	deps[1].srcSubpass = 0;
	deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
	deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	VkRenderPassCreateInfo rpci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
	rpci.attachmentCount = 2;
	rpci.pAttachments = att;
	rpci.subpassCount = 1;
	rpci.pSubpasses = &sub;
	rpci.dependencyCount = 2;
	rpci.pDependencies = deps;
	if (vkCreateRenderPass(m_ctx->device().device, &rpci, nullptr, &m_effectsPass) != VK_SUCCESS) {
		error = "effects render pass";
		return false;
	}
	att[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
	att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	if (vkCreateRenderPass(m_ctx->device().device, &rpci, nullptr, &m_effectsFrontPass) != VK_SUCCESS) {
		error = "effects render pass, second half";
		return false;
	}
	return true;
}

bool VsdViewportRenderer::createTargets(VkExtent2D extent)
{
	const vk::Device& d = m_ctx->device();
	for (Target& t : m_targets) {
		VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		ici.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
		ici.imageType = VK_IMAGE_TYPE_2D;
		ici.format = VK_FORMAT_R8G8B8A8_SRGB;
		ici.extent = { extent.width, extent.height, 1 };
		ici.mipLevels = 1;
		ici.arrayLayers = 1;
		ici.samples = VK_SAMPLE_COUNT_1_BIT;
		ici.tiling = VK_IMAGE_TILING_OPTIMAL;
		ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
			| VK_IMAGE_USAGE_TRANSFER_SRC_BIT;	// a liquid copies what is behind it
		ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		if (vkCreateImage(d.device, &ici, nullptr, &t.image) != VK_SUCCESS)
			return false;
		VkMemoryRequirements req;
		vkGetImageMemoryRequirements(d.device, t.image, &req);
		VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
		mai.allocationSize = req.size;
		mai.memoryTypeIndex = vk::findMemoryType(d, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (vkAllocateMemory(d.device, &mai, nullptr, &t.memory) != VK_SUCCESS)
			return false;
		vkBindImageMemory(d.device, t.image, t.memory, 0);
		VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
		vci.image = t.image;
		vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		vci.format = VK_FORMAT_R8G8B8A8_SRGB;
		vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		vkCreateImageView(d.device, &vci, nullptr, &t.srgb);
		vci.format = VK_FORMAT_R8G8B8A8_UNORM;
		vkCreateImageView(d.device, &vci, nullptr, &t.unorm);

		// the effects pass's depth buffer
		ici.flags = 0;
		ici.format = m_depthFormat;
		ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
		if (vkCreateImage(d.device, &ici, nullptr, &t.depth) != VK_SUCCESS)
			return false;
		vkGetImageMemoryRequirements(d.device, t.depth, &req);
		mai.allocationSize = req.size;
		mai.memoryTypeIndex = vk::findMemoryType(d, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (vkAllocateMemory(d.device, &mai, nullptr, &t.depthMemory) != VK_SUCCESS)
			return false;
		vkBindImageMemory(d.device, t.depth, t.depthMemory, 0);
		vci.image = t.depth;
		vci.format = m_depthFormat;
		vci.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
		vkCreateImageView(d.device, &vci, nullptr, &t.depthView);
		const VkImageView views[2] = { t.unorm, t.depthView };
		VkFramebufferCreateInfo fci{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
		fci.renderPass = m_effectsPass;
		fci.attachmentCount = 2;
		fci.pAttachments = views;
		fci.width = extent.width;
		fci.height = extent.height;
		fci.layers = 1;
		if (!t.srgb || !t.unorm || !t.depthView || vkCreateFramebuffer(d.device, &fci, nullptr, &t.effects) != VK_SUCCESS)
			return false;

		VkDescriptorImageInfo ii{ m_sampler, t.unorm, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		VkWriteDescriptorSet w{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
		w.dstSet = t.set;
		w.descriptorCount = 1;
		w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		w.pImageInfo = &ii;
		vkUpdateDescriptorSets(d.device, 1, &w, 0, nullptr);
	}
	m_extent = extent;
	return true;
}

void VsdViewportRenderer::destroyTargets()
{
	const VkDevice dev = m_ctx->device().device;
	for (Target& t : m_targets) {
		if (t.effects) vkDestroyFramebuffer(dev, t.effects, nullptr);
		if (t.depthView) vkDestroyImageView(dev, t.depthView, nullptr);
		if (t.depth) vkDestroyImage(dev, t.depth, nullptr);
		if (t.depthMemory) vkFreeMemory(dev, t.depthMemory, nullptr);
		t.effects = VK_NULL_HANDLE;
		t.depthView = VK_NULL_HANDLE;
		t.depth = VK_NULL_HANDLE;
		t.depthMemory = VK_NULL_HANDLE;
		if (t.srgb) vkDestroyImageView(dev, t.srgb, nullptr);
		if (t.unorm) vkDestroyImageView(dev, t.unorm, nullptr);
		if (t.image) vkDestroyImage(dev, t.image, nullptr);
		if (t.memory) vkFreeMemory(dev, t.memory, nullptr);
		t.srgb = t.unorm = VK_NULL_HANDLE;
		t.image = VK_NULL_HANDLE;
		t.memory = VK_NULL_HANDLE;
	}
	m_extent = { 0, 0 };
}

bool VsdViewportRenderer::opaqueImage(const std::shared_ptr<const Model>& model, int image)
{
	const auto key = std::make_pair(model.get(), image);
	auto it = m_opaqueImages.find(key);
	if (it != m_opaqueImages.end() && !it->second.first.expired())
		return it->second.second;
	bool opaque = true;
	if (image < int(model->images.size())) {
		const std::vector<uint8_t>& rgba = model->images[size_t(image)].rgba;
		for (size_t i = 3; i < rgba.size(); i += 4)
			if (rgba[i] < 255) {
				opaque = false;
				break;
			}
	}
	m_opaqueImages[key] = { model, opaque };
	return opaque;
}

bool VsdViewportRenderer::drawnByVsd(const MeshDraw& md, const MeshNodeDraw& nd)
{
	// Solid, lit and not skinned: what vsd's opaque path draws the same way.
	// The rest stays with Renderer3D, which has the blend modes, skinning and
	// fades.
	// Glass is vsd's own see-through material, its glow baked into the
	// mesh's texture sets; the mesh's alpha is left out, so neither hands it
	// to Renderer3D.
	const bool glass = md.glass > 0.f;
	if (!md.model || md.unlit || (md.emissive > 0.f && !glass) || md.blend != BlendMode::Alpha || md.tint.a < 0.999f)
		return false;
	const Model& m = *md.model;
	if (nd.mesh < 0 || nd.mesh >= int(m.meshes.size()) || nd.jointOffset >= 0)
		return false;
	const ModelMesh& mesh = m.meshes[size_t(nd.mesh)];
	if (mesh.primitives.empty())
		return false;
	auto refused = m_refused.find({ md.model.get(), nd.mesh });
	if (refused != m_refused.end() && !refused->second.expired())
		return false;
	for (const ModelPrimitive& p : mesh.primitives) {
		if (p.skinned || p.indexCount < 3)
			return false;
		if (p.material >= 0 && p.material < int(m.materials.size())) {
			// vsd culls back faces: a two-sided surface would vanish from behind.
			const ModelMaterial& mat = m.materials[size_t(p.material)];
			if (mat.doubleSided)
				return false;
			if (glass)
				continue;
			if (mat.blend || mat.baseColor.a < 0.999f || glm::any(glm::greaterThan(mat.emissive, glm::vec3(0.f))))
				return false;
			// vsd draws its parts opaque: see-through texels stay with Renderer3D.
			if (mat.baseColorImage >= 0 && !opaqueImage(md.model, mat.baseColorImage))
				return false;
		}
	}
	return true;
}

std::shared_ptr<const vsd::GltfModel> VsdViewportRenderer::vsdMesh(const std::shared_ptr<const Model>& model, int mesh,
	float glass, float frost, float glow, const glm::vec3& glowTint)
{
	auto key = std::make_tuple(model.get(), mesh, glass, frost, glow, glowTint.r, glowTint.g, glowTint.b);
	auto it = m_meshes.find(key);
	if (it != m_meshes.end() && !it->second.first.expired())
		return it->second.second;

	const Model& m = *model;
	vsd::ModelBuilder builder;
	std::map<std::pair<int, int>, uint32_t> sets;	// (model image, material) -> texture set
	for (const ModelPrimitive& p : m.meshes[size_t(mesh)].primitives) {
		std::vector<vsd::Vertex> vertices;
		std::vector<uint32_t> indices;
		// Whole triangles only, as Renderer3D draws them: vsd refuses the rest.
		const uint32_t count = p.indexCount - p.indexCount % 3;
		vertices.reserve(count);
		indices.reserve(count);
		// The primitive's own vertices, renumbered from 0.
		std::map<uint32_t, uint32_t> remap;
		for (uint32_t i = 0; i < count; ++i) {
			const uint32_t src = uint32_t(int64_t(m.indices[p.firstIndex + i]) + p.vertexOffset);
			auto [r, added] = remap.emplace(src, uint32_t(vertices.size()));
			if (added) {
				const ModelVertex& v = m.vertices[src];
				vsd::Vertex out;
				out.position = v.pos;
				out.normal = v.normal;
				out.uv = glm::vec4(v.uv, 0.f, 0.f);
				vertices.push_back(out);
			}
			indices.push_back(r->second);
		}
		uint32_t set = 0;
		const ModelMaterial* mat = p.material >= 0 && p.material < int(m.materials.size())
			? &m.materials[size_t(p.material)] : nullptr;
		int image = mat ? mat->baseColorImage : -1;
		// An image the loader could not read draws untextured, as in Renderer3D.
		if (image >= int(m.images.size()) || (image >= 0 && !usableImage(m.images[size_t(image)])))
			image = -1;
		// As Renderer3D: the material's emissive, plus the tinted base colour
		// times the track's glow. Only glass reaches vsd with either.
		const glm::vec3 emissive = glass > 0.f
			? (mat ? mat->emissive : glm::vec3(0.f)) + glm::vec3(mat ? mat->baseColor : glm::vec4(1.f)) * glowTint * glow
			: glm::vec3(0.f);
		const bool glows = glm::any(glm::greaterThan(emissive, glm::vec3(0.f)));
		// Glowing parts each need their own set: the emissive is per set.
		if (image >= 0 || glows) {
			const auto setKey = std::make_pair(image, glows ? p.material : -2);
			auto s = sets.find(setKey);
			if (s == sets.end()) {
				vsd::MaterialTextures maps;
				if (image >= 0) {
					const ModelImage& img = m.images[size_t(image)];
					maps.slots[vsd::MaterialTextures::BaseColor].image = builder.addImage(uint32_t(img.width), uint32_t(img.height), img.rgba);
				}
				maps.emissive = emissive;
				s = sets.emplace(setKey, builder.addTextureSet(maps)).first;
			}
			set = s->second;
		}
		// Colours are set per object by editMaterial(); this is a placeholder,
		// but for whether it is glass and frosted, which vsd fixes at build.
		const vsd::Material placeholder = glass > 0.f
			? material(mat ? mat->baseColor : glm::vec4(1.f), glm::vec4(1.f), glass, frost) : vsd::Material{};
		builder.addPart(std::move(vertices), std::move(indices), placeholder, set);
	}
	std::shared_ptr<const vsd::GltfModel> built = builder.build();
	m_meshes[key] = { model, built };
	return built;
}

bool VsdViewportRenderer::build(const std::map<SlotKey, const MeshDraw*>& wanted,
	const std::map<SlotKey, const MeshDraw*>& preload, VkExtent2D extent)
{
	// Forget the geometry of models that are gone, and the glass and glowing
	// variants, which are rebuilt for what this scene wants: kept, every
	// value a slider passed through would stay.
	for (auto it = m_meshes.begin(); it != m_meshes.end();) {
		const float glass = std::get<2>(it->first), frost = std::get<3>(it->first), glow = std::get<4>(it->first);
		const bool variant = glass > 0.f || frost > 0.f || glow > 0.f;
		it = it->second.first.expired() || variant ? m_meshes.erase(it) : std::next(it);
	}
	for (auto it = m_opaqueImages.begin(); it != m_opaqueImages.end();)
		it = it->second.first.expired() ? m_opaqueImages.erase(it) : std::next(it);
	for (auto it = m_refused.begin(); it != m_refused.end();)
		it = it->second.expired() ? m_refused.erase(it) : std::next(it);

	// Keep the slots whose model is still loaded, add the wanted ones.
	std::map<SlotKey, Slot> slots;
	std::vector<vsd::SceneObject> objects;

	vsd::SceneObject ground;
	ground.primitive = vsd::Primitive::Plane;
	ground.model = glm::scale(glm::mat4(1.f), glm::vec3(2.f * kGroundHalf, 1.f, 2.f * kGroundHalf));
	ground.material.color = kGroundColor;
	ground.material.roughness = 0.9f;
	ground.grid = true;
	ground.name = "ground";
	objects.push_back(ground);

	auto add = [&](const SlotKey& key, const std::shared_ptr<const Model>& model, int mesh, const glm::vec4& tint,
				   const glm::mat4& world, float glass, float frost, float glow, const glm::vec3& glowTint) {
		Slot s;
		s.model = model;
		s.mesh = mesh;
		s.object = uint32_t(objects.size());
		for (const ModelPrimitive& p : model->meshes[size_t(mesh)].primitives)
			s.bases.push_back(p.material >= 0 && p.material < int(model->materials.size())
				? model->materials[size_t(p.material)].baseColor : glm::vec4(1.f));
		vsd::SceneObject o;
		try {
			o.mesh = vsdMesh(model, mesh, glass, glass > 0.f ? frost : 0.f, glow, glowTint);
		} catch (const std::exception& e) {
			// A mesh vsd cannot take: Renderer3D draws it from the next frame.
			std::cerr << "fxforge: vsd-render: " << e.what() << "\n";
			m_refused[{ model.get(), mesh }] = model;
			return;
		}
		o.model = world;
		o.name = "track " + std::to_string(key.first) + " node " + std::to_string(key.second);
		objects.push_back(o);
		s.tint = tint;
		s.glass = glass;
		s.frost = glass > 0.f ? frost : 0.f;
		s.glow = glow;
		s.glowTint = glowTint;
		s.hidden = world == kHidden;
		slots.emplace(key, std::move(s));
	};
	for (const auto& [key, md] : wanted) {
		const MeshNodeDraw* nd = nullptr;
		for (const MeshNodeDraw& n : md->nodes)
			if (n.node == key.second) {
				nd = &n;
				break;
			}
		add(key, md->model, nd->mesh, glm::vec4(-1.f), nd->world, md->glass, md->frost, glowOf(*md), glowTintOf(*md));
	}
	for (const auto& [key, md] : preload) {
		if (wanted.count(key))
			continue;
		for (const MeshNodeDraw& n : md->nodes)
			if (n.node == key.second) {
				add(key, md->model, n.mesh, glm::vec4(-1.f), kHidden, md->glass, md->frost, glowOf(*md), glowTintOf(*md));
				break;
			}
	}
	// Older slots stay plain: as glass they would keep the glass passes on
	// and their variants baked for an effect no longer shown. Glass coming
	// back rebuilds, as anything new does.
	for (auto& [key, s] : m_slots) {
		if (wanted.count(key) || preload.count(key))
			continue;
		if (std::shared_ptr<const Model> model = s.model.lock())
			if (s.mesh >= 0 && s.mesh < int(model->meshes.size()))
				add(key, model, s.mesh, glm::vec4(-1.f), kHidden, 0.f, 0.f, 0.f, glm::vec3(1.f));
	}

	m_failed = true;
	bool transparent = false, frosted = false;
	for (const auto& [key, s] : slots) {
		transparent = transparent || s.glass > 0.f;
		frosted = frosted || (s.glass > 0.f && s.frost > 0.f);
	}
	// The current renderer takes the new scene and keeps its pipelines and
	// shadow cubes: far quicker than a new one, which compiles every pipeline.
	// Glass appearing or going changes the passes: that needs a new one.
	bool swapped = false;
	if (m_renderer && transparent == m_transparent && frosted == m_frosted) {
		try {
			m_renderer->setScene(vsd::buildScene("fxforge", objects));
			swapped = true;
		} catch (const std::exception& e) {
			// A scene setScene() cannot take, or one it failed half way through:
			// a new renderer, below.
			std::cerr << "fxforge: vsd-render: " << e.what() << "\n";
		}
	}
	try {
		if (!swapped) {
			// One renderer per device at a time: the old one goes first, and
			// the shadow pipelines made for its passes with it.
			std::string err;
			m_r3d.setShadowTarget(Renderer3DShadowTarget{}, err);
			m_renderer.reset();
			vsd::RenderTarget target;
			target.format = VK_FORMAT_R8G8B8A8_SRGB;
			target.extent = extent;
			target.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			target.colorMode = vsd::ColorMode::Srgb;
			m_renderer = std::make_unique<vsd::Renderer>(*m_device, config(), vsd::buildScene("fxforge", objects), target);
		}
	} catch (const std::exception& e) {
		std::cerr << "fxforge: vsd-render: " << e.what() << "\n";
		// Kept without a renderer: the next attempt waits for a new mesh.
		m_slots = std::move(slots);
		fallBack();
		return false;
	}

	const vsd::SceneData& scene = m_renderer->scene();
	for (auto& [key, s] : slots) {
		if (s.object < scene.objects.size())
			s.materials = scene.objects[s.object].materials;
		s.materials.resize(s.bases.size(), UINT32_MAX);
	}
	m_slots = std::move(slots);
	m_groundShown = true;
	m_transparent = transparent;
	m_frosted = frosted;
	if (swapped) {
		m_failed = false;
		return true;	// same passes, same hooks
	}
	if (!hook()) {
		m_renderer.reset();
		fallBack();
		return false;
	}
	m_failed = false;
	return true;
}

bool VsdViewportRenderer::hook()
{
	// Effects draw after vsd's frame, in display colours as the classic
	// backend draws them in the window, so they look the same; vsd's
	// tonemap would dim and flatten them.
	std::string error;
	if (!m_r3d.setTarget(sceneTarget(m_effectsPass), error)) {
		std::cerr << "fxforge: " << error << "\n";
		return false;
	}

	// Without shadow pipelines Renderer3D's meshes just cast no shadow.
	const vsd::Renderer::ShadowDrawTarget st = m_renderer->shadowDrawTarget();
	Renderer3DShadowTarget shadow;
	shadow.renderPass = st.renderPass;
	shadow.subpass = st.subpass;
	shadow.colorAttachments = st.colorAttachmentCount;
	shadow.multiview = st.multiview;
	shadow.colorFormat = st.colorFormat;
	shadow.depthFormat = st.depthFormat;
	if (!m_r3d.setShadowTarget(shadow, error)) {
		std::cerr << "fxforge: " << error << "\n";
		m_renderer->setShadowDraw(nullptr);
		return true;
	}
	m_renderer->setShadowDraw([this](VkCommandBuffer cmd, const vsd::Renderer::ShadowDrawContext& c) {
		m_r3d.recordShadow(cmd, c.view, c.viewCount, c.faceViewProj, c.lightPos);
	});
	return true;
}

Renderer3DTarget VsdViewportRenderer::sceneTarget(VkRenderPass pass) const
{
	if (m_glowing) return m_glow.target();
	Renderer3DTarget t;
	t.renderPass = pass;
	return t;
}

void VsdViewportRenderer::fallBack()
{
	m_renderer.reset();
	m_failed = true;
	std::string error;
	// On failure Renderer3D draws nothing until a later setTarget() works.
	if (!m_r3d.setTarget(sceneTarget(m_ctx->renderPass()), error))
		std::cerr << "fxforge: " << error << "\n";
	m_r3d.setShadowTarget(Renderer3DShadowTarget{}, error);
}

void VsdViewportRenderer::prepare(const ViewportFrame& frame)
{
	m_rect = frame.rect;
	m_background = frame.background;
	m_fxaaOn = frame.fxaa;
	m_frame = m_ctx->frameIndex();
	m_drawn = false;
	m_direct = false;
	const VkExtent2D extent = frame.rect.extent;
	if (extent.width == 0 || extent.height == 0 || !m_device)
		return;
	m_glowing = m_glow.start(*m_ctx, frame.glow, extent);

	// What vsd draws this frame, by slot.
	const RenderList& list = *frame.list;
	std::map<SlotKey, const MeshDraw*> wanted;
	std::vector<std::vector<bool>> mine(list.meshes.size());
	bool rebuild = !m_renderer && !m_failed;
	for (size_t mi = 0; mi < list.meshes.size(); ++mi) {
		const MeshDraw& md = list.meshes[mi];
		mine[mi].assign(md.nodes.size(), false);
		for (size_t ni = 0; ni < md.nodes.size(); ++ni) {
			const MeshNodeDraw& nd = md.nodes[ni];
			if (!drawnByVsd(md, nd))
				continue;
			const SlotKey key{ md.trackId, nd.node };
			if (wanted.count(key))
				continue;	// the same node twice: Renderer3D draws the second
			wanted[key] = &md;
			mine[mi][ni] = true;
			auto it = m_slots.find(key);
			if (it == m_slots.end() || it->second.model.lock() != md.model || it->second.mesh != nd.mesh
				|| !sameGlass(it->second, md))
				rebuild = true;
		}
	}

	// What the effect can draw later: built now, hidden, so the scene need
	// not change when it appears.
	std::map<SlotKey, const MeshDraw*> preload;
	if (frame.preload)
		for (const MeshDraw& md : frame.preload->meshes)
			for (const MeshNodeDraw& nd : md.nodes) {
				const SlotKey key{ md.trackId, nd.node };
				if (wanted.count(key) || preload.count(key) || !drawnByVsd(md, nd))
					continue;
				preload[key] = &md;
				auto it = m_slots.find(key);
				if (it == m_slots.end() || it->second.model.lock() != md.model || it->second.mesh != nd.mesh
					|| !sameGlass(it->second, md))
					rebuild = true;
			}

	auto sameSize = [](VkExtent2D a, VkExtent2D b) { return a.width == b.width && a.height == b.height; };
	if (!sameSize(extent, m_extent) && !sameSize(extent, m_badExtent)) {
		m_ctx->waitIdle();
		destroyTargets();
		if (createTargets(extent)) {
			m_badExtent = { 0, 0 };
			if (m_renderer) {
				try {
					m_renderer->setTargetExtent(extent);
				} catch (const std::exception& e) {
					std::cerr << "fxforge: vsd-render: " << e.what() << "\n";
					fallBack();
				}
			} else {
				rebuild = true;	// vsd may have failed for want of targets
			}
		} else {
			// Not retried until the size changes: Renderer3D draws into the window.
			std::cerr << "fxforge: vsd-render: no " << extent.width << "x" << extent.height << " targets\n";
			destroyTargets();
			m_badExtent = extent;
			fallBack();
		}
	}
	const bool targets = sameSize(extent, m_extent);
	if (rebuild && targets) {
		m_ctx->waitIdle();
		build(wanted, preload, extent);
	}
	m_direct = !m_renderer || !targets;
	const Renderer3DTarget target = sceneTarget(m_direct ? m_ctx->renderPass() : m_effectsPass);
	std::string error;
	if (target != m_r3d.target() && !m_r3d.setTarget(target, error)) std::cerr << "fxforge: " << error << "\n";
	if (m_direct) {
		// vsd could not build: Renderer3D draws everything into the window.
		Renderer3DFrame f;
		f.list = frame.list;
		f.assets = frame.assets;
		f.camera = frame.camera;
		f.aspect = float(extent.width) / float(extent.height);
		f.lines = frame.lines;
		f.extent = extent;
		f.background = frame.background;
		f.grid = frame.grid ? GridLines::Full : GridLines::None;
		f.hdr = m_glowing;
		m_r3d.prepare(f);
		if (m_glowing) m_glow.draw(m_ctx->cmd(), m_r3d, VK_NULL_HANDLE, m_background);
		return;
	}

	// Place this frame's objects, hide the rest.
	m_vsdDraws = 0;
	for (auto& [key, s] : m_slots) {
		auto w = wanted.find(key);
		if (w == wanted.end()) {
			if (!s.hidden) {
				m_renderer->setObjectTransform(s.object, kHidden);
				s.hidden = true;
			}
			continue;
		}
		const MeshDraw& md = *w->second;
		for (const MeshNodeDraw& nd : md.nodes)
			if (nd.node == key.second) {
				m_renderer->setObjectTransform(s.object, nd.world);
				break;
			}
		s.hidden = false;
		m_vsdDraws += s.bases.size();
		if (s.tint != md.tint || s.frost != md.frost) {
			s.tint = md.tint;
			s.frost = md.frost;
			for (size_t k = 0; k < s.bases.size() && k < s.materials.size(); ++k)
				if (s.materials[k] != UINT32_MAX)
					m_renderer->editMaterial(s.materials[k], material(s.bases[k], md.tint, s.glass, s.frost));
		}
	}
	if (frame.grid != m_groundShown) {
		m_renderer->setObjectTransform(0, frame.grid
			? glm::scale(glm::mat4(1.f), glm::vec3(2.f * kGroundHalf, 1.f, 2.f * kGroundHalf)) : kHidden);
		m_groundShown = frame.grid;
	}
	if (frame.grid)
		++m_vsdDraws;

	// Renderer3D: everything vsd does not draw, after vsd's frame. What vsd
	// drew solid, and its ground, only write depth, to hide effects behind them.
	const OrbitCamera& camera = *frame.camera;
	const float aspect = float(extent.width) / float(extent.height);
	Renderer3DFrame f;
	f.list = frame.list;
	f.assets = frame.assets;
	f.camera = frame.camera;
	f.aspect = aspect;
	f.lines = frame.lines;
	f.extent = extent;
	f.background = frame.background;
	f.grid = frame.grid ? GridLines::Axes : GridLines::None;
	f.lightDir = kLightDir;
	f.skipNode = [&mine](size_t mi, size_t ni) { return mi < mine.size() && ni < mine[mi].size() && mine[mi][ni]; };
	f.depthOnlyNode = [&list](size_t mi, size_t) { return list.meshes[mi].glass <= 0.f; };
	// vsd's ground is one-sided: seen from below it hides nothing.
	f.groundDepth = frame.grid && camera.position().y > 0.f ? kGroundHalf : 0.f;
	f.groundColor = kGroundColor;
	f.hdr = m_glowing;
	m_r3d.prepare(f);

	vsd::FrameContext fc;
	fc.view = camera.view();
	fc.proj = camera.projection(aspect);
	fc.cameraPos = camera.position();
	fc.lights[0].position = camera.target + kLightDir * kLightDistance;
	fc.lights[0].color = glm::vec3(1.f, 0.96f, 0.9f);
	fc.lights[0].intensity = 2.6f;
	fc.ambientIntensity = 0.35f;
	fc.skyColor = untonemapped(frame.background);
	try {
		const Target& t = m_targets[m_frame];
		m_renderer->recordFrame(m_ctx->cmd(), fc, vsd::TargetImage{ t.image, t.srgb });
		m_drawn = true;
	} catch (const std::exception& e) {
		std::cerr << "fxforge: vsd-render: " << e.what() << "\n";
	}
	if (m_drawn) {
		const Target& t = m_targets[m_frame];
		if (m_glowing) m_glow.draw(m_ctx->cmd(), m_r3d, t.unorm, m_background);
		VkClearValue clears[2]{};
		clears[1].depthStencil = { 1.f, 0 };
		VkRenderPassBeginInfo rpbi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
		rpbi.renderPass = m_effectsPass;
		rpbi.framebuffer = t.effects;
		rpbi.renderArea = { { 0, 0 }, m_extent };
		rpbi.clearValueCount = 2;
		rpbi.pClearValues = clears;
		vkCmdBeginRenderPass(m_ctx->cmd(), &rpbi, VK_SUBPASS_CONTENTS_INLINE);
		const VkRect2D all{ { 0, 0 }, m_extent };
		if (m_glowing) m_glow.composite(m_ctx->cmd(), m_effectsPass, all);
		else m_r3d.recordBehind(m_ctx->cmd(), all, nullptr);
		if (!m_glowing && m_r3d.wantsBackdrop()) {
			vkCmdEndRenderPass(m_ctx->cmd());
			m_r3d.takeBackdrop(m_ctx->cmd(), t.image);
			rpbi.renderPass = m_effectsFrontPass;
			vkCmdBeginRenderPass(m_ctx->cmd(), &rpbi, VK_SUBPASS_CONTENTS_INLINE);
			m_r3d.recordFront(m_ctx->cmd(), all);
		}
		vkCmdEndRenderPass(m_ctx->cmd());
	}
}

void VsdViewportRenderer::record(VkCommandBuffer cmd)
{
	if (m_rect.extent.width == 0 || m_rect.extent.height == 0)
		return;
	if (m_direct) {
		if (m_glowing) m_glow.composite(cmd, m_ctx->renderPass(), m_rect);
		else m_r3d.record(cmd, m_rect, &m_background);
		return;
	}
	if (!m_drawn) {
		VkClearAttachment clear{};
		clear.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		clear.clearValue.color = { { m_background.r, m_background.g, m_background.b, 1.f } };
		VkClearRect cr{ m_rect, 0, 1 };
		vkCmdClearAttachments(cmd, 1, &clear, 1, &cr);
		return;
	}
	VkViewport vp{ float(m_rect.offset.x), float(m_rect.offset.y), float(m_rect.extent.width), float(m_rect.extent.height), 0.f, 1.f };
	vkCmdSetViewport(cmd, 0, 1, &vp);
	vkCmdSetScissor(cmd, 0, 1, &m_rect);
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_fxaaOn ? m_fxaa : m_blit);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_fxaaOn ? m_fxaaLayout : m_blitLayout, 0, 1,
		&m_targets[m_frame].set, 0, nullptr);
	vkCmdDraw(cmd, 3, 1, 0, 0);
}

void VsdViewportRenderer::shutdown()
{
	if (!m_ctx)
		return;
	m_ctx->waitIdle();
	m_renderer.reset();
	m_device.reset();
	m_meshes.clear();
	m_opaqueImages.clear();
	m_slots.clear();
	m_r3d.shutdown();
	m_glow.shutdown();
	const VkDevice dev = m_ctx->device().device;
	destroyTargets();
	if (m_effectsPass) vkDestroyRenderPass(dev, m_effectsPass, nullptr);
	m_effectsPass = VK_NULL_HANDLE;
	if (m_effectsFrontPass) vkDestroyRenderPass(dev, m_effectsFrontPass, nullptr);
	m_effectsFrontPass = VK_NULL_HANDLE;
	if (m_blitPool) vkDestroyDescriptorPool(dev, m_blitPool, nullptr);
	m_blitEffect.reset();	// the pipeline and the layouts, after the sets
	if (m_sampler) vkDestroySampler(dev, m_sampler, nullptr);
	m_blit = m_fxaa = VK_NULL_HANDLE;
	m_blitLayout = m_fxaaLayout = VK_NULL_HANDLE;
	m_blitSetLayout = VK_NULL_HANDLE;
	m_blitPool = VK_NULL_HANDLE;
	m_sampler = VK_NULL_HANDLE;
	m_ctx = nullptr;
}

} // namespace

std::unique_ptr<ViewportRenderer> makeVsdViewportRenderer()
{
	return std::make_unique<VsdViewportRenderer>();
}

} // namespace fx
