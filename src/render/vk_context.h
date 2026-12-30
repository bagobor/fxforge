#pragma once

// The window's Vulkan setup: instance, device, swapchain, one render pass
// with colour and depth, frames in flight, and a read-back of the last
// presented image for screenshots.
//
// Offscreen, there is no window, surface or swapchain: frames go to one
// image of a given size, which only readPixels() ever shows. That is what
// headless runs draw to, on machines with no display at all.

#include "render/vk_utils.h"

#include <glm/glm.hpp>

#include <string>
#include <vector>

struct GLFWwindow;

namespace fx::vk {

class Context {
public:
	static constexpr uint32_t kFramesInFlight = 2;

	/// Call glfwInitVulkanLoader before glfwInit (see main.cpp).
	bool init(GLFWwindow* window, bool vsync, bool validation, std::string& error);
	/// No window: frames are drawn to an image of this size in pixels.
	bool initOffscreen(uint32_t width, uint32_t height, bool validation, std::string& error);
	bool offscreen() const { return m_offscreen; }
	void shutdown();

	/// Waits for the frame slot, acquires an image and begins the frame's
	/// command buffer, outside any render pass: work that renders offscreen
	/// goes here. False when nothing can be drawn (minimised). A frame drawn
	/// `aside` goes to an image of its own and is never presented, so the
	/// window keeps what it shows; end it with `capture`.
	bool beginFrame(bool aside = false);
	/// Begins the window's render pass, cleared to `clear`.
	void beginPass(const glm::vec4& clear);
	/// Ends the pass (beginning it first if nobody did), submits and presents.
	/// With `capture`, the image is also copied back and can be read with
	/// readPixels() after this returns.
	void endFrame(bool capture = false);

	/// Has endFrame wait for the GPU and take the time of each frame, for
	/// measuring; frames no longer overlap.
	void setTiming(bool on);
	/// Milliseconds the GPU spent on the last frame.
	double gpuMs() const { return m_gpuMs; }
	/// Whether that came from the GPU's own clock. Otherwise it is the time
	/// from handing the frame over to its end, which counts the way there.
	bool gpuClock() const { return m_gpuClock; }

	VkCommandBuffer cmd() const { return m_frames[m_frame].cmd; }
	uint32_t frameIndex() const { return m_frame; }
	VkExtent2D extent() const { return m_extent; }

	/// RGBA8 rows, top first, of the last captured frame.
	bool readPixels(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);

	const Device& device() const { return m_dev; }
	VkInstance instance() const { return m_instance; }
	VkRenderPass renderPass() const { return m_renderPass; }
	bool portabilitySwizzle() const { return m_portabilitySwizzle; }
	/// The core features vkCreateDevice enabled, and whether multiview was.
	const VkPhysicalDeviceFeatures& enabledFeatures() const { return m_features; }
	bool multiviewEnabled() const { return m_multiview; }
	VkFormat colorFormat() const { return m_format; }
	VkFormat depthFormat() const { return m_depthFormat; }
	void waitIdle() const;

private:
	bool start(bool validation, std::string& error);
	bool createDevice(std::string& error);
	bool createTargets();
	bool createRenderPass(VkImageLayout finalLayout, VkRenderPass& out);
	bool createColorImage(VkImage& image, VkDeviceMemory& memory);
	VkFramebuffer createFramebuffer(VkImageView color);
	bool createAside();
	bool createSwapchain(std::string& error);
	void destroySwapchain();
	bool recreateSwapchain();

	struct Frame {
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		VkFence fence = VK_NULL_HANDLE;
		VkSemaphore imageAvailable = VK_NULL_HANDLE;
	};

	GLFWwindow* m_window = nullptr;
	bool m_offscreen = false;
	VkDeviceMemory m_offscreenMemory = VK_NULL_HANDLE;	///< of the one offscreen image
	bool m_vsync = true;
	VkInstance m_instance = VK_NULL_HANDLE;
	VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
	VkSurfaceKHR m_surface = VK_NULL_HANDLE;
	Device m_dev;
	bool m_portabilitySwizzle = false;
	VkPhysicalDeviceFeatures m_features{};
	bool m_multiview = false;

	VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
	VkFormat m_format = VK_FORMAT_B8G8R8A8_UNORM;
	VkFormat m_depthFormat = VK_FORMAT_D32_SFLOAT;
	VkExtent2D m_extent{ 0, 0 };
	std::vector<VkImage> m_images;
	std::vector<VkImageView> m_views;
	std::vector<VkFramebuffer> m_framebuffers;
	std::vector<VkSemaphore> m_renderFinished;	///< per swapchain image
	VkImage m_depth = VK_NULL_HANDLE;
	VkDeviceMemory m_depthMemory = VK_NULL_HANDLE;
	VkImageView m_depthView = VK_NULL_HANDLE;
	VkRenderPass m_renderPass = VK_NULL_HANDLE;
	VkCommandPool m_pool = VK_NULL_HANDLE;

	// A window's image for frames it does not show, made on the first one.
	// Its pass differs in the final layout alone, so pipelines serve both.
	VkImage m_aside = VK_NULL_HANDLE;
	VkDeviceMemory m_asideMemory = VK_NULL_HANDLE;
	VkImageView m_asideView = VK_NULL_HANDLE;
	VkFramebuffer m_asideFramebuffer = VK_NULL_HANDLE;
	VkRenderPass m_asidePass = VK_NULL_HANDLE;
	bool m_drawingAside = false;

	Frame m_frames[kFramesInFlight];
	uint32_t m_frame = 0;
	uint32_t m_image = 0;
	bool m_inFrame = false;
	bool m_inPass = false;

	bool m_timing = false;
	VkQueryPool m_timestamps = VK_NULL_HANDLE;	///< null where the GPU has no clock to read
	double m_timestampMs = 0.0;	///< of one tick
	double m_gpuMs = 0.0;
	bool m_gpuClock = false;

	Buffer m_readback;
	uint32_t m_readbackW = 0, m_readbackH = 0;
	bool m_readbackValid = false;
};

} // namespace fx::vk
