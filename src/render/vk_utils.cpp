#include "render/vk_utils.h"

#include <cstring>

namespace fx::vk {

uint32_t findMemoryType(const Device& d, uint32_t typeBits, VkMemoryPropertyFlags props)
{
	VkPhysicalDeviceMemoryProperties mp;
	vkGetPhysicalDeviceMemoryProperties(d.physical, &mp);
	for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
		if ((typeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props)
			return i;
	return UINT32_MAX;
}

bool Buffer::create(const Device& d, VkDeviceSize sz, VkBufferUsageFlags usage, bool hostVisible)
{
	destroy(d);
	VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	bci.size = sz > 0 ? sz : 16;
	bci.usage = usage;
	bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(d.device, &bci, nullptr, &buffer) != VK_SUCCESS)
		return false;

	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(d.device, buffer, &req);
	const VkMemoryPropertyFlags props = hostVisible
		? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
		: VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = findMemoryType(d, req.memoryTypeBits, props);
	if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(d.device, &mai, nullptr, &memory) != VK_SUCCESS) {
		destroy(d);
		return false;
	}
	vkBindBufferMemory(d.device, buffer, memory, 0);
	size = bci.size;
	if (hostVisible && vkMapMemory(d.device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
		destroy(d);
		return false;
	}
	return true;
}

void Buffer::destroy(const Device& d)
{
	if (mapped) vkUnmapMemory(d.device, memory);
	if (buffer) vkDestroyBuffer(d.device, buffer, nullptr);
	if (memory) vkFreeMemory(d.device, memory, nullptr);
	buffer = VK_NULL_HANDLE;
	memory = VK_NULL_HANDLE;
	mapped = nullptr;
	size = 0;
}

void submitNow(const Device& d, const std::function<void(VkCommandBuffer)>& record)
{
	VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	ai.commandPool = d.uploadPool;
	ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	ai.commandBufferCount = 1;
	VkCommandBuffer cmd;
	if (vkAllocateCommandBuffers(d.device, &ai, &cmd) != VK_SUCCESS)
		return;
	VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(cmd, &bi);
	record(cmd);
	vkEndCommandBuffer(cmd);

	VkFenceCreateInfo fci{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VkFence fence;
	vkCreateFence(d.device, &fci, nullptr, &fence);
	VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	si.commandBufferCount = 1;
	si.pCommandBuffers = &cmd;
	vkQueueSubmit(d.queue, 1, &si, fence);
	vkWaitForFences(d.device, 1, &fence, VK_TRUE, UINT64_MAX);
	vkDestroyFence(d.device, fence, nullptr);
	vkFreeCommandBuffers(d.device, d.uploadPool, 1, &cmd);
}

bool uploadBuffer(const Device& d, Buffer& out, const void* data, VkDeviceSize size, VkBufferUsageFlags usage)
{
	if (!out.create(d, size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false))
		return false;
	if (size == 0)
		return true;
	Buffer staging;
	if (!staging.create(d, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) {
		out.destroy(d);
		return false;
	}
	std::memcpy(staging.mapped, data, size_t(size));
	submitNow(d, [&](VkCommandBuffer cmd) {
		VkBufferCopy copy{ 0, 0, size };
		vkCmdCopyBuffer(cmd, staging.buffer, out.buffer, 1, &copy);
	});
	staging.destroy(d);
	return true;
}

bool Texture::create(const Device& d, uint32_t w, uint32_t h, const void* rgba, bool srgb)
{
	destroy(d);
	const VkFormat format = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
	VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	ici.imageType = VK_IMAGE_TYPE_2D;
	ici.format = format;
	ici.extent = { w, h, 1 };
	ici.mipLevels = 1;
	ici.arrayLayers = 1;
	ici.samples = VK_SAMPLE_COUNT_1_BIT;
	ici.tiling = VK_IMAGE_TILING_OPTIMAL;
	ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(d.device, &ici, nullptr, &image) != VK_SUCCESS)
		return false;
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(d.device, image, &req);
	VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = findMemoryType(d, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(d.device, &mai, nullptr, &memory) != VK_SUCCESS) {
		destroy(d);
		return false;
	}
	vkBindImageMemory(d.device, image, memory, 0);

	const VkDeviceSize bytes = VkDeviceSize(w) * h * 4;
	Buffer staging;
	if (!staging.create(d, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) {
		destroy(d);
		return false;
	}
	std::memcpy(staging.mapped, rgba, size_t(bytes));
	submitNow(d, [&](VkCommandBuffer cmd) {
		VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = image;
		b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
			0, nullptr, 0, nullptr, 1, &b);
		VkBufferImageCopy region{};
		region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.imageExtent = { w, h, 1 };
		vkCmdCopyBufferToImage(cmd, staging.buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
			0, nullptr, 0, nullptr, 1, &b);
	});
	staging.destroy(d);

	VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	vci.image = image;
	vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vci.format = format;
	vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	if (vkCreateImageView(d.device, &vci, nullptr, &view) != VK_SUCCESS) {
		destroy(d);
		return false;
	}
	width = w;
	height = h;
	return true;
}

void Texture::destroy(const Device& d)
{
	if (view) vkDestroyImageView(d.device, view, nullptr);
	if (image) vkDestroyImage(d.device, image, nullptr);
	if (memory) vkFreeMemory(d.device, memory, nullptr);
	view = VK_NULL_HANDLE;
	image = VK_NULL_HANDLE;
	memory = VK_NULL_HANDLE;
	width = height = 0;
}

VkShaderModule createShader(VkDevice device, const uint32_t* code, size_t bytes)
{
	VkShaderModuleCreateInfo ci{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	ci.codeSize = bytes;
	ci.pCode = code;
	VkShaderModule m = VK_NULL_HANDLE;
	vkCreateShaderModule(device, &ci, nullptr, &m);
	return m;
}

} // namespace fx::vk
