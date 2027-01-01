#pragma once

// Fluid particles drawn as one smooth body of liquid (shaders/fluid.slang).
//
// Renderer3D hands over the instances of every fluid track that asks for a
// surface. Outside the main pass measure() draws them as balls into targets of
// its own, how thick the liquid is and where it starts, and smooths that
// depth; draw() then shades the liquid over the scene in the main pass. What
// works on the whole picture skips what lies beside the liquid.
// All tracks of a frame make one surface, so two liquids flow together.

#include "render/vk_context.h"
#include "render/vk_utils.h"

#include <glm/glm.hpp>

#include <functional>
#include <memory>
#include <span>
#include <string>

namespace sfx::vk {
class Effect;
}

namespace fx {

class FluidSurface {
public:
	/// The balls of one track.
	struct Balls {
		VkBuffer instances = VK_NULL_HANDLE;	///< Renderer3D's ParticleInstance each
		uint32_t first = 0, count = 0;
		glm::vec4 tint{ 1.f };	///< alpha: how much of it is there
		float stretch = 0.f;
		float emissive = 0.f;
		float smoothing = 0.5f;
	};
	struct View {
		glm::mat4 view{ 1.f }, proj{ 1.f };
		glm::vec3 lightDir{ 0.f, 1.f, 0.f };	///< towards the light
		glm::vec3 background{ 0.f };			///< display colour, for what the liquid mirrors
		VkExtent2D extent{};					///< of the viewport, in pixels
		bool hdr = false;						///< the picture is R16G16B16A16_SFLOAT, not R8G8B8A8
	};

	FluidSurface();
	~FluidSurface();
	FluidSurface(const FluidSurface&) = delete;
	FluidSurface& operator=(const FluidSurface&) = delete;

	bool init(vk::Context& ctx, std::string& error);
	void shutdown();

	/// The pass measure() calls `solids` in, for their pipelines: two colour
	/// attachments they must not write, and a depth buffer.
	VkRenderPass thicknessPass() const { return m_thicknessPass; }
	static constexpr uint32_t kThicknessTargets = 2;

	/// Outside a render pass. `solids` draws the depth of what can hide the
	/// liquid, with the viewport set. False when there is no memory for the
	/// targets: the caller then draws sprites.
	bool measure(VkCommandBuffer cmd, const View& view, std::span<const Balls> balls,
		const std::function<void(VkCommandBuffer)>& solids);
	/// Copies the picture so far, an image of the view's size and format that is
	/// ready to be sampled, for the liquid to bend. Outside a render pass,
	/// between measure() and draw(). Without it the liquid only tints.
	void takeBackdrop(VkCommandBuffer cmd, VkImage image);
	/// In the main pass, with the viewport set. `pipeline` from makePipeline().
	void draw(VkCommandBuffer cmd, VkPipeline pipeline) const;
	/// The pipeline draw() needs for a pass. Kept until shutdown().
	VkPipeline makePipeline(VkRenderPass pass, uint32_t subpass, VkSampleCountFlagBits samples, std::string& error);

private:
	struct Image {
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
	};
	enum Set { FromFirst, FromSecond, kSetCount };	///< by the depth map and the sums they read

	bool createPasses(std::string& error);
	bool createTargets(VkExtent2D extent, bool hdr);
	void destroyTargets();
	bool createImage(Image& out, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect);
	void destroyImage(Image& i);
	void writeFrame(const View& view, bool backdrop);
	void drawRows(VkCommandBuffer cmd) const;

	vk::Context* m_ctx = nullptr;
	vk::Device m_dev;
	std::unique_ptr<sfx::vk::Effect> m_fx;
	VkPipelineLayout m_layout = VK_NULL_HANDLE;
	VkShaderStageFlags m_pushStages = 0;
	VkRenderPass m_thicknessPass = VK_NULL_HANDLE, m_depthPass = VK_NULL_HANDLE, m_tilePass = VK_NULL_HANDLE;
	VkRenderPass m_smoothPass[2]{}, m_softenPass[2]{};	///< clears its target; keeps what is there
	VkPipeline m_tile = VK_NULL_HANDLE, m_thickness = VK_NULL_HANDLE, m_depth = VK_NULL_HANDLE, m_smooth = VK_NULL_HANDLE, m_soften = VK_NULL_HANDLE;
	VkSampler m_nearest = VK_NULL_HANDLE, m_linear = VK_NULL_HANDLE;
	VkDescriptorPool m_pool = VK_NULL_HANDLE;
	vk::Buffer m_frames[vk::Context::kFramesInFlight];
	VkDescriptorSet m_sets[vk::Context::kFramesInFlight][kSetCount]{};

	// One of each serves every frame in flight: the queue runs them in order
	// and the passes' dependencies keep them apart.
	Image m_color[2], m_look[2], m_solid, m_map[2], m_backdrop, m_tileMap;
	VkFramebuffer m_tileTarget = VK_NULL_HANDLE, m_thicknessTarget = VK_NULL_HANDLE, m_depthTarget = VK_NULL_HANDLE, m_smoothTarget[2]{}, m_softenTarget[2]{};
	VkExtent2D m_extent{}, m_badExtent{};
	bool m_hdr = false, m_badHdr = false;	///< the backdrop's format
	VkExtent2D m_tiles{};		///< how many across and down
	View m_view;
};

} // namespace fx
