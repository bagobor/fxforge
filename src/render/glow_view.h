#pragma once

// An effect drawn with a glow around what is bright (Effect::glow,
// shaders/glow.slang).
//
// Renderer3D draws into a picture of floats here instead of the backend's
// target, so colours keep what passes 1. draw() then spreads the bright parts,
// and composite() puts the result where the picture was to go. Both viewport
// renderers use it, and only while the effect glows.

#include "core/effect.h"
#include "render/renderer3d.h"
#include "render/vk_context.h"
#include "render/vk_utils.h"

#include <glm/glm.hpp>

#include <map>
#include <memory>
#include <string>

namespace sfx::vk {
class Effect;
}

namespace fx {

class GlowView {
public:
	GlowView();
	~GlowView();
	GlowView(const GlowView&) = delete;
	GlowView& operator=(const GlowView&) = delete;

	/// Whether this frame glows: then draw() and composite(). Before
	/// Renderer3D::prepare(). Makes what a view of this size needs the first
	/// time it is asked to. False too when that fails: draw without it then.
	bool start(vk::Context& ctx, const Glow& glow, VkExtent2D extent);
	void shutdown();

	/// What Renderer3D's pipelines draw in: its target for draw().
	Renderer3DTarget target() const { return { m_scenePass, 0, VK_SAMPLE_COUNT_1_BIT }; }

	/// Outside a render pass: draws the frame `scene` prepared, with
	/// Renderer3DFrame::hdr set, over `under` (a picture in display colours of
	/// the view's size, ready to be sampled) or over `background`, and its glow.
	void draw(VkCommandBuffer cmd, Renderer3D& scene, VkImageView under, const glm::vec3& background);

	/// Inside `pass`, one that outlives this: puts the last draw() into `rect`.
	void composite(VkCommandBuffer cmd, VkRenderPass pass, const VkRect2D& rect);

private:
	struct Image {
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
	};
	static constexpr int kLevels = 8;	///< glow::kMaxLevels

	bool init(vk::Context& ctx, std::string& error);
	bool resize(VkExtent2D extent);
	bool createPasses(std::string& error);
	bool createTargets(VkExtent2D extent);
	void destroyTargets();
	bool createImage(Image& out, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect);
	void destroyImage(Image& i);
	void writeSet(VkDescriptorSet set, VkImageView image, VkImageView glow);
	VkPipeline pipeline(const char* name, VkRenderPass pass);

	vk::Context* m_ctx = nullptr;
	vk::Device m_dev;
	std::unique_ptr<sfx::vk::Effect> m_fx;
	VkPipelineLayout m_layout = VK_NULL_HANDLE;
	VkShaderStageFlags m_pushStages = 0;
	VkSampler m_sampler = VK_NULL_HANDLE;
	VkDescriptorPool m_pool = VK_NULL_HANDLE;
	/// The scene from nothing, the scene going on, a level from nothing, a level blended onto.
	VkRenderPass m_scenePass = VK_NULL_HANDLE, m_frontPass = VK_NULL_HANDLE, m_levelPass = VK_NULL_HANDLE, m_blendPass = VK_NULL_HANDLE;
	VkPipeline m_under = VK_NULL_HANDLE, m_bright = VK_NULL_HANDLE, m_down = VK_NULL_HANDLE, m_up = VK_NULL_HANDLE;

	// One of each serves every frame in flight: the queue runs them in order
	// and the passes' dependencies keep them apart.
	Image m_scene, m_depth, m_level[kLevels];
	VkFramebuffer m_sceneTarget = VK_NULL_HANDLE, m_levelTarget[kLevels]{};
	VkDescriptorSet m_sceneSet = VK_NULL_HANDLE;	///< the scene, and the finest level
	VkDescriptorSet m_levelSet[kLevels]{};			///< each level
	VkDescriptorSet m_underSet[vk::Context::kFramesInFlight]{};
	std::map<VkRenderPass, VkPipeline> m_composite;
	Glow m_glow;
	bool m_failed = false;	///< init() did: not tried again
	VkExtent2D m_extent{}, m_badExtent{};
	int m_levels = 0;
};

} // namespace fx
