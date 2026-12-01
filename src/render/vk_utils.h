#pragma once

// Small Vulkan helpers: buffers and images with their memory, and one-shot
// command submission for uploads.

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <functional>

namespace fx::vk {

struct Device {
	VkPhysicalDevice physical = VK_NULL_HANDLE;
	VkDevice device = VK_NULL_HANDLE;
	VkQueue queue = VK_NULL_HANDLE;
	uint32_t queueFamily = 0;
	VkCommandPool uploadPool = VK_NULL_HANDLE;
};

uint32_t findMemoryType(const Device& d, uint32_t typeBits, VkMemoryPropertyFlags props);

/// A buffer with its own memory. Host-visible buffers stay mapped.
struct Buffer {
	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkDeviceSize size = 0;
	void* mapped = nullptr;

	bool create(const Device& d, VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible);
	void destroy(const Device& d);
	explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};

/// A sampled 2D RGBA8 texture with a view.
struct Texture {
	VkImage image = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE;
	uint32_t width = 0, height = 0;

	bool create(const Device& d, uint32_t w, uint32_t h, const void* rgba, bool srgb = false);
	void destroy(const Device& d);
	explicit operator bool() const { return image != VK_NULL_HANDLE; }
};

/// Records `record` into a fresh command buffer, submits it and waits.
void submitNow(const Device& d, const std::function<void(VkCommandBuffer)>& record);

/// A buffer filled from host data through a staging copy.
bool uploadBuffer(const Device& d, Buffer& out, const void* data, VkDeviceSize size, VkBufferUsageFlags usage);

VkShaderModule createShader(VkDevice device, const uint32_t* code, size_t bytes);

} // namespace fx::vk
