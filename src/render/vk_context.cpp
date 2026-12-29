#define VK_ENABLE_BETA_EXTENSIONS
#include "render/vk_context.h"

#define GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace fx::vk {

namespace {

#ifndef VK_KHR_portability_subset
// Vulkan's headers dropped the extension in 1.4.370; MoltenVK still has it.
// The declaration they had, whose layout and value drivers know:
constexpr VkStructureType VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR = VkStructureType(1000163000);
struct VkPhysicalDevicePortabilitySubsetFeaturesKHR {
	VkStructureType sType;
	void* pNext;
	VkBool32 constantAlphaColorBlendFactors;
	VkBool32 events;
	VkBool32 imageViewFormatReinterpretation;
	VkBool32 imageViewFormatSwizzle;
	VkBool32 imageView2DOn3DImage;
	VkBool32 multisampleArrayImage;
	VkBool32 mutableComparisonSamplers;
	VkBool32 pointPolygons;
	VkBool32 samplerMipLodBias;
	VkBool32 separateStencilMaskRef;
	VkBool32 shaderSampleRateInterpolationFunctions;
	VkBool32 tessellationIsolines;
	VkBool32 tessellationPointMode;
	VkBool32 triangleFans;
	VkBool32 vertexAttributeAccessBeyondStride;
};
#endif

// An environment switch: 1, true, yes or on (any case) turn it on.
bool envFlag(const char* name)
{
	const char* v = std::getenv(name);
	if (!v)
		return false;
	std::string s(v);
	for (char& c : s)
		c = char(std::tolower(static_cast<unsigned char>(c)));
	return s == "1" || s == "true" || s == "yes" || s == "on";
}

bool hasExtension(const std::vector<VkExtensionProperties>& list, const char* name)
{
	for (const auto& e : list)
		if (std::strcmp(e.extensionName, name) == 0)
			return true;
	return false;
}

VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*)
{
	if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
		std::fprintf(stderr, "[vulkan] %s\n", data->pMessage);
	return VK_FALSE;
}

} // namespace

bool Context::init(GLFWwindow* window, bool vsync, bool validation, std::string& error)
{
	m_window = window;
	m_vsync = vsync;
	m_offscreen = false;
	return start(validation, error);
}

bool Context::initOffscreen(uint32_t width, uint32_t height, bool validation, std::string& error)
{
	if (width == 0 || height == 0) {
		error = "an offscreen target needs a size";
		return false;
	}
	m_window = nullptr;
	m_vsync = false;
	m_offscreen = true;
	m_extent = { width, height };
	return start(validation, error);
}

bool Context::start(bool validation, std::string& error)
{
	uint32_t count = 0;
	vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
	std::vector<VkExtensionProperties> available(count);
	vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());

	// a window needs the surface extensions; an offscreen target needs none
	std::vector<const char*> exts;
	if (!m_offscreen) {
		uint32_t glfwCount = 0;
		const char** glfwExts = glfwGetRequiredInstanceExtensions(&glfwCount);
		if (!glfwExts) {
			error = "GLFW found no Vulkan surface support";
			return false;
		}
		exts.assign(glfwExts, glfwExts + glfwCount);
	}

	VkInstanceCreateInfo ici{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
	// MoltenVK is a portability implementation: the loader lists it only
	// when the instance asks for portability enumeration.
	if (hasExtension(available, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
		exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
		ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
	}
	if (hasExtension(available, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
		exts.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);

	std::vector<const char*> layers;
	if (validation) {
		uint32_t lc = 0;
		vkEnumerateInstanceLayerProperties(&lc, nullptr);
		std::vector<VkLayerProperties> lp(lc);
		vkEnumerateInstanceLayerProperties(&lc, lp.data());
		for (const auto& l : lp)
			if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0)
				layers.push_back("VK_LAYER_KHRONOS_validation");
		if (layers.empty())
			std::fprintf(stderr, "Vulkan validation layer not found\n");
		if (hasExtension(available, VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
			exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
		else
			validation = false;
	}

	VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
	app.pApplicationName = "FX Forge";
	app.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
	app.pEngineName = "fxforge";
	app.apiVersion = VK_API_VERSION_1_1;
	ici.pApplicationInfo = &app;
	ici.enabledExtensionCount = uint32_t(exts.size());
	ici.ppEnabledExtensionNames = exts.data();
	ici.enabledLayerCount = uint32_t(layers.size());
	ici.ppEnabledLayerNames = layers.data();
	if (vkCreateInstance(&ici, nullptr, &m_instance) != VK_SUCCESS) {
		error = "vkCreateInstance failed";
		return false;
	}

	if (validation) {
		auto create = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT");
		if (create) {
			VkDebugUtilsMessengerCreateInfoEXT mci{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
			mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
			mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
				| VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
			mci.pfnUserCallback = debugCallback;
			create(m_instance, &mci, nullptr, &m_messenger);
		}
	}

	if (!m_offscreen && glfwCreateWindowSurface(m_instance, m_window, nullptr, &m_surface) != VK_SUCCESS) {
		error = "glfwCreateWindowSurface failed";
		return false;
	}
	if (!createDevice(error))
		return false;

	VkCommandPoolCreateInfo pci{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pci.queueFamilyIndex = m_dev.queueFamily;
	vkCreateCommandPool(m_dev.device, &pci, nullptr, &m_pool);
	pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	vkCreateCommandPool(m_dev.device, &pci, nullptr, &m_dev.uploadPool);

	for (Frame& f : m_frames) {
		VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
		ai.commandPool = m_pool;
		ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		ai.commandBufferCount = 1;
		vkAllocateCommandBuffers(m_dev.device, &ai, &f.cmd);
		VkFenceCreateInfo fci{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
		fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
		vkCreateFence(m_dev.device, &fci, nullptr, &f.fence);
		VkSemaphoreCreateInfo sci{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
		vkCreateSemaphore(m_dev.device, &sci, nullptr, &f.imageAvailable);
	}

	// Depth format: D32 if it can be an attachment, else D24S8.
	for (VkFormat f : { VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT }) {
		VkFormatProperties fp;
		vkGetPhysicalDeviceFormatProperties(m_dev.physical, f, &fp);
		if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
			m_depthFormat = f;
			break;
		}
	}

	// The surface format decides the render pass, so pick it first. Offscreen
	// keeps the format windows usually have, so both draw alike.
	uint32_t fc = 0;
	if (!m_offscreen)
		vkGetPhysicalDeviceSurfaceFormatsKHR(m_dev.physical, m_surface, &fc, nullptr);
	std::vector<VkSurfaceFormatKHR> formats(fc);
	if (!m_offscreen)
		vkGetPhysicalDeviceSurfaceFormatsKHR(m_dev.physical, m_surface, &fc, formats.data());
	m_format = formats.empty() ? VK_FORMAT_B8G8R8A8_UNORM : formats[0].format;
	for (const auto& f : formats)
		if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
			m_format = f.format;
			break;
		}

	// offscreen, a frame ends ready to be copied back
	if (!createRenderPass(m_offscreen ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, m_renderPass)) {
		error = "vkCreateRenderPass failed";
		return false;
	}
	return createSwapchain(error);
}

bool Context::createRenderPass(VkImageLayout finalLayout, VkRenderPass& out)
{
	VkAttachmentDescription att[2]{};
	att[0].format = m_format;
	att[0].samples = VK_SAMPLE_COUNT_1_BIT;
	att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	att[0].finalLayout = finalLayout;
	att[1].format = m_depthFormat;
	att[1].samples = VK_SAMPLE_COUNT_1_BIT;
	att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	VkAttachmentReference colorRef{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkAttachmentReference depthRef{ 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
	VkSubpassDescription sub{};
	sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	sub.colorAttachmentCount = 1;
	sub.pColorAttachments = &colorRef;
	sub.pDepthStencilAttachment = &depthRef;
	VkSubpassDependency dep{};
	dep.srcSubpass = VK_SUBPASS_EXTERNAL;
	dep.dstSubpass = 0;
	dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
		| VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	dep.dstStageMask = dep.srcStageMask;
	dep.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
		| VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
	VkRenderPassCreateInfo rpci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
	rpci.attachmentCount = 2;
	rpci.pAttachments = att;
	rpci.subpassCount = 1;
	rpci.pSubpasses = &sub;
	rpci.dependencyCount = 1;
	rpci.pDependencies = &dep;
	return vkCreateRenderPass(m_dev.device, &rpci, nullptr, &out) == VK_SUCCESS;
}

bool Context::createDevice(std::string& error)
{
	uint32_t count = 0;
	vkEnumeratePhysicalDevices(m_instance, &count, nullptr);
	std::vector<VkPhysicalDevice> devices(count);
	vkEnumeratePhysicalDevices(m_instance, &count, devices.data());

	// The first device with a graphics queue that can present; discrete GPUs first.
	int bestScore = -1;
	for (VkPhysicalDevice pd : devices) {
		uint32_t qc = 0;
		vkGetPhysicalDeviceQueueFamilyProperties(pd, &qc, nullptr);
		std::vector<VkQueueFamilyProperties> qf(qc);
		vkGetPhysicalDeviceQueueFamilyProperties(pd, &qc, qf.data());
		for (uint32_t i = 0; i < qc; ++i) {
			VkBool32 present = m_offscreen ? VK_TRUE : VK_FALSE;
			if (!m_offscreen)
				vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, m_surface, &present);
			if (!(qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !present)
				continue;
			VkPhysicalDeviceProperties props;
			vkGetPhysicalDeviceProperties(pd, &props);
			const int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2
				: props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 0;
			if (score > bestScore) {
				bestScore = score;
				m_dev.physical = pd;
				m_dev.queueFamily = i;
			}
			break;
		}
	}
	if (!m_dev.physical) {
		error = m_offscreen ? "no Vulkan device found" : "no Vulkan device can draw to this window";
		return false;
	}

	uint32_t ec = 0;
	vkEnumerateDeviceExtensionProperties(m_dev.physical, nullptr, &ec, nullptr);
	std::vector<VkExtensionProperties> available(ec);
	vkEnumerateDeviceExtensionProperties(m_dev.physical, nullptr, &ec, available.data());
	std::vector<const char*> exts;
	if (!m_offscreen)
		exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);

	const float priority = 1.f;
	VkDeviceQueueCreateInfo qci{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	qci.queueFamilyIndex = m_dev.queueFamily;
	qci.queueCount = 1;
	qci.pQueuePriorities = &priority;

	VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	dci.queueCreateInfoCount = 1;
	dci.pQueueCreateInfos = &qci;

	// A portability device (MoltenVK) must enable its subset extension; the
	// GUI reads one-channel textures through swizzled views, which need
	// imageViewFormatSwizzle.
	VkPhysicalDevicePortabilitySubsetFeaturesKHR portability{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR };
	if (hasExtension(available, "VK_KHR_portability_subset")) {
		exts.push_back("VK_KHR_portability_subset");
		auto getFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(m_instance, "vkGetPhysicalDeviceFeatures2");
		if (!getFeatures2)
			getFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(m_instance, "vkGetPhysicalDeviceFeatures2KHR");
		if (getFeatures2) {
			VkPhysicalDeviceFeatures2 features{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
			features.pNext = &portability;
			getFeatures2(m_dev.physical, &features);
			const VkBool32 swizzle = portability.imageViewFormatSwizzle;
			portability = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR };
			portability.imageViewFormatSwizzle = swizzle;
			m_portabilitySwizzle = swizzle == VK_TRUE;
			dci.pNext = &portability;
		}
	}
	// What the vsd-render backend needs (imageCubeArray) or uses when present
	// (independentBlend, samplerAnisotropy, multiview for its shadow cubes).
	VkPhysicalDeviceFeatures supported{};
	vkGetPhysicalDeviceFeatures(m_dev.physical, &supported);
	m_features = {};
	m_features.imageCubeArray = supported.imageCubeArray;
	m_features.independentBlend = supported.independentBlend;
	m_features.samplerAnisotropy = supported.samplerAnisotropy;
	dci.pEnabledFeatures = &m_features;
	VkPhysicalDeviceMultiviewFeatures multiview{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES };
	{
		VkPhysicalDeviceProperties props;
		vkGetPhysicalDeviceProperties(m_dev.physical, &props);
		auto getFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(m_instance, "vkGetPhysicalDeviceFeatures2");
		// vsd-render itself skips multiview on CPU devices (lavapipe crashes
		// on its multiview shadow pass), so it is enabled wherever it exists.
		// FXFORGE_NO_MULTIVIEW=1 (or true/yes) leaves it off, to test the path
		// for devices without it.
		const bool allowMultiview = !envFlag("FXFORGE_NO_MULTIVIEW");
		if (allowMultiview && getFeatures2 && props.apiVersion >= VK_API_VERSION_1_1) {
			VkPhysicalDeviceFeatures2 features{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
			features.pNext = &multiview;
			getFeatures2(m_dev.physical, &features);
			if (multiview.multiview) {
				multiview = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES };
				multiview.multiview = VK_TRUE;
				multiview.pNext = const_cast<void*>(dci.pNext);
				dci.pNext = &multiview;
				m_multiview = true;
			}
		}
	}
	dci.enabledExtensionCount = uint32_t(exts.size());
	dci.ppEnabledExtensionNames = exts.data();
	if (vkCreateDevice(m_dev.physical, &dci, nullptr, &m_dev.device) != VK_SUCCESS) {
		error = "vkCreateDevice failed";
		return false;
	}
	vkGetDeviceQueue(m_dev.device, m_dev.queueFamily, 0, &m_dev.queue);
	return true;
}

bool Context::createSwapchain(std::string& error)
{
	if (m_offscreen) {
		VkImage image = VK_NULL_HANDLE;
		if (!createColorImage(image, m_offscreenMemory)) {
			error = "could not create the offscreen image";
			return false;
		}
		m_images = { image };
		return createTargets();
	}

	VkSurfaceCapabilitiesKHR caps;
	vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_dev.physical, m_surface, &caps);
	int fbw = 0, fbh = 0;
	glfwGetFramebufferSize(m_window, &fbw, &fbh);
	if (caps.currentExtent.width != UINT32_MAX)
		m_extent = caps.currentExtent;
	else
		m_extent = { uint32_t(fbw), uint32_t(fbh) };
	m_extent.width = std::clamp(m_extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
	m_extent.height = std::clamp(m_extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
	if (m_extent.width == 0 || m_extent.height == 0)
		return true;	// minimised: try again later

	uint32_t pmc = 0;
	vkGetPhysicalDeviceSurfacePresentModesKHR(m_dev.physical, m_surface, &pmc, nullptr);
	std::vector<VkPresentModeKHR> modes(pmc);
	vkGetPhysicalDeviceSurfacePresentModesKHR(m_dev.physical, m_surface, &pmc, modes.data());
	VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
	if (!m_vsync) {
		for (VkPresentModeKHR m : modes)
			if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = m;
		if (mode == VK_PRESENT_MODE_FIFO_KHR)
			for (VkPresentModeKHR m : modes)
				if (m == VK_PRESENT_MODE_MAILBOX_KHR) mode = m;
	}

	uint32_t imageCount = caps.minImageCount + 1;
	if (caps.maxImageCount && imageCount > caps.maxImageCount)
		imageCount = caps.maxImageCount;

	VkSwapchainCreateInfoKHR sci{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
	sci.surface = m_surface;
	sci.minImageCount = imageCount;
	sci.imageFormat = m_format;
	sci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
	sci.imageExtent = m_extent;
	sci.imageArrayLayers = 1;
	// TRANSFER_SRC so a frame can be read back for a screenshot.
	sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
		| (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
	sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	sci.preTransform = caps.currentTransform;
	sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR))
		sci.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
	sci.presentMode = mode;
	sci.clipped = VK_TRUE;
	sci.oldSwapchain = m_swapchain;
	VkSwapchainKHR swapchain;
	if (vkCreateSwapchainKHR(m_dev.device, &sci, nullptr, &swapchain) != VK_SUCCESS) {
		error = "vkCreateSwapchainKHR failed";
		return false;
	}
	if (m_swapchain)
		vkDestroySwapchainKHR(m_dev.device, m_swapchain, nullptr);
	m_swapchain = swapchain;

	uint32_t n = 0;
	vkGetSwapchainImagesKHR(m_dev.device, m_swapchain, &n, nullptr);
	m_images.resize(n);
	vkGetSwapchainImagesKHR(m_dev.device, m_swapchain, &n, m_images.data());
	return createTargets();
}

/// A colour image of the frame's size, to draw to and copy from.
bool Context::createColorImage(VkImage& image, VkDeviceMemory& memory)
{
	VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	ici.imageType = VK_IMAGE_TYPE_2D;
	ici.format = m_format;
	ici.extent = { m_extent.width, m_extent.height, 1 };
	ici.mipLevels = 1;
	ici.arrayLayers = 1;
	ici.samples = VK_SAMPLE_COUNT_1_BIT;
	ici.tiling = VK_IMAGE_TILING_OPTIMAL;
	ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	if (vkCreateImage(m_dev.device, &ici, nullptr, &image) != VK_SUCCESS)
		return false;
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(m_dev.device, image, &req);
	VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = findMemoryType(m_dev, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (vkAllocateMemory(m_dev.device, &mai, nullptr, &memory) != VK_SUCCESS) {
		vkDestroyImage(m_dev.device, image, nullptr);
		image = VK_NULL_HANDLE;
		return false;
	}
	vkBindImageMemory(m_dev.device, image, memory, 0);
	return true;
}

/// With the one depth image, which the passes' dependency keeps in order.
VkFramebuffer Context::createFramebuffer(VkImageView color)
{
	VkImageView attachments[2] = { color, m_depthView };
	VkFramebufferCreateInfo fci{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
	fci.renderPass = m_renderPass;
	fci.attachmentCount = 2;
	fci.pAttachments = attachments;
	fci.width = m_extent.width;
	fci.height = m_extent.height;
	fci.layers = 1;
	VkFramebuffer framebuffer = VK_NULL_HANDLE;
	vkCreateFramebuffer(m_dev.device, &fci, nullptr, &framebuffer);
	return framebuffer;
}

bool Context::createAside()
{
	if (!m_asidePass && !createRenderPass(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_asidePass))
		return false;
	if (!createColorImage(m_aside, m_asideMemory))
		return false;
	VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	vci.image = m_aside;
	vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vci.format = m_format;
	vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	vkCreateImageView(m_dev.device, &vci, nullptr, &m_asideView);
	m_asideFramebuffer = createFramebuffer(m_asideView);
	return m_asideFramebuffer != VK_NULL_HANDLE;
}

/// The depth image and a framebuffer for each colour image.
bool Context::createTargets()
{
	const uint32_t n = uint32_t(m_images.size());

	// depth
	VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	ici.imageType = VK_IMAGE_TYPE_2D;
	ici.format = m_depthFormat;
	ici.extent = { m_extent.width, m_extent.height, 1 };
	ici.mipLevels = 1;
	ici.arrayLayers = 1;
	ici.samples = VK_SAMPLE_COUNT_1_BIT;
	ici.tiling = VK_IMAGE_TILING_OPTIMAL;
	ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	vkCreateImage(m_dev.device, &ici, nullptr, &m_depth);
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(m_dev.device, m_depth, &req);
	VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = findMemoryType(m_dev, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	vkAllocateMemory(m_dev.device, &mai, nullptr, &m_depthMemory);
	vkBindImageMemory(m_dev.device, m_depth, m_depthMemory, 0);
	VkImageViewCreateInfo dvci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	dvci.image = m_depth;
	dvci.viewType = VK_IMAGE_VIEW_TYPE_2D;
	dvci.format = m_depthFormat;
	dvci.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
	vkCreateImageView(m_dev.device, &dvci, nullptr, &m_depthView);

	m_views.resize(n);
	m_framebuffers.resize(n);
	m_renderFinished.resize(n);
	for (uint32_t i = 0; i < n; ++i) {
		VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
		vci.image = m_images[i];
		vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		vci.format = m_format;
		vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		vkCreateImageView(m_dev.device, &vci, nullptr, &m_views[i]);
		m_framebuffers[i] = createFramebuffer(m_views[i]);
		VkSemaphoreCreateInfo semci{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
		vkCreateSemaphore(m_dev.device, &semci, nullptr, &m_renderFinished[i]);
	}
	return true;
}

void Context::destroySwapchain()
{
	for (VkFramebuffer fb : m_framebuffers) vkDestroyFramebuffer(m_dev.device, fb, nullptr);
	for (VkImageView v : m_views) vkDestroyImageView(m_dev.device, v, nullptr);
	for (VkSemaphore s : m_renderFinished) vkDestroySemaphore(m_dev.device, s, nullptr);
	m_framebuffers.clear();
	m_views.clear();
	m_renderFinished.clear();
	if (m_asideFramebuffer) vkDestroyFramebuffer(m_dev.device, m_asideFramebuffer, nullptr);
	if (m_asideView) vkDestroyImageView(m_dev.device, m_asideView, nullptr);
	if (m_aside) vkDestroyImage(m_dev.device, m_aside, nullptr);
	if (m_asideMemory) vkFreeMemory(m_dev.device, m_asideMemory, nullptr);
	m_asideFramebuffer = VK_NULL_HANDLE;
	m_asideView = VK_NULL_HANDLE;
	m_aside = VK_NULL_HANDLE;
	m_asideMemory = VK_NULL_HANDLE;
	if (m_offscreen) {
		for (VkImage image : m_images) vkDestroyImage(m_dev.device, image, nullptr);
		if (m_offscreenMemory) vkFreeMemory(m_dev.device, m_offscreenMemory, nullptr);
		m_offscreenMemory = VK_NULL_HANDLE;
	}
	m_images.clear();
	if (m_depthView) vkDestroyImageView(m_dev.device, m_depthView, nullptr);
	if (m_depth) vkDestroyImage(m_dev.device, m_depth, nullptr);
	if (m_depthMemory) vkFreeMemory(m_dev.device, m_depthMemory, nullptr);
	m_depthView = VK_NULL_HANDLE;
	m_depth = VK_NULL_HANDLE;
	m_depthMemory = VK_NULL_HANDLE;
}

bool Context::recreateSwapchain()
{
	vkDeviceWaitIdle(m_dev.device);
	destroySwapchain();
	std::string error;
	if (!createSwapchain(error)) {
		std::fprintf(stderr, "%s\n", error.c_str());
		return false;
	}
	return true;
}

void Context::setTiming(bool on)
{
	m_timing = on;
	if (!on || m_timestamps)
		return;
	uint32_t count = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(m_dev.physical, &count, nullptr);
	std::vector<VkQueueFamilyProperties> families(count);
	vkGetPhysicalDeviceQueueFamilyProperties(m_dev.physical, &count, families.data());
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(m_dev.physical, &props);
	if (families[m_dev.queueFamily].timestampValidBits == 0 || props.limits.timestampPeriod <= 0.f)
		return;
	VkQueryPoolCreateInfo qi{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
	qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
	qi.queryCount = 2;
	if (vkCreateQueryPool(m_dev.device, &qi, nullptr, &m_timestamps) != VK_SUCCESS)
		m_timestamps = VK_NULL_HANDLE;
	m_timestampMs = double(props.limits.timestampPeriod) * 1e-6;
}

bool Context::beginFrame(bool aside)
{
	Frame& f = m_frames[m_frame];
	m_drawingAside = aside && !m_offscreen;	// offscreen shows nothing anyway
	if (m_offscreen) {
		if (m_images.empty())
			return false;
		vkWaitForFences(m_dev.device, 1, &f.fence, VK_TRUE, UINT64_MAX);
		m_image = 0;
	} else {
		int fbw = 0, fbh = 0;
		glfwGetFramebufferSize(m_window, &fbw, &fbh);
		if (fbw == 0 || fbh == 0)
			return false;
		if (m_images.empty() || uint32_t(fbw) != m_extent.width || uint32_t(fbh) != m_extent.height) {
			if (!recreateSwapchain() || m_images.empty())
				return false;
		}

		vkWaitForFences(m_dev.device, 1, &f.fence, VK_TRUE, UINT64_MAX);
		if (m_drawingAside) {
			if (!m_asideFramebuffer && !createAside())
				return false;
		} else {
			VkResult r = vkAcquireNextImageKHR(m_dev.device, m_swapchain, UINT64_MAX, f.imageAvailable, VK_NULL_HANDLE, &m_image);
			if (r == VK_ERROR_OUT_OF_DATE_KHR) {
				recreateSwapchain();
				return false;
			}
			if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
				return false;
		}
	}
	vkResetFences(m_dev.device, 1, &f.fence);

	vkResetCommandBuffer(f.cmd, 0);
	VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(f.cmd, &bi);
	if (m_timing && m_timestamps) {
		vkCmdResetQueryPool(f.cmd, m_timestamps, 0, 2);
		vkCmdWriteTimestamp(f.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_timestamps, 0);
	}
	m_inFrame = true;
	m_inPass = false;
	return true;
}

void Context::beginPass(const glm::vec4& clear)
{
	if (!m_inFrame || m_inPass)
		return;
	VkClearValue clears[2];
	clears[0].color = { { clear.r, clear.g, clear.b, clear.a } };
	clears[1].depthStencil = { 1.f, 0 };
	VkRenderPassBeginInfo rbi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
	rbi.renderPass = m_drawingAside ? m_asidePass : m_renderPass;
	rbi.framebuffer = m_drawingAside ? m_asideFramebuffer : m_framebuffers[m_image];
	rbi.renderArea = { { 0, 0 }, m_extent };
	rbi.clearValueCount = 2;
	rbi.pClearValues = clears;
	vkCmdBeginRenderPass(m_frames[m_frame].cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
	m_inPass = true;
}

void Context::endFrame(bool capture)
{
	if (!m_inFrame)
		return;
	if (!m_inPass)
		beginPass(glm::vec4(0.f, 0.f, 0.f, 1.f));	// needs m_inFrame still set
	m_inFrame = false;
	Frame& f = m_frames[m_frame];
	vkCmdEndRenderPass(f.cmd);
	m_inPass = false;

	if (capture) {
		const VkDeviceSize bytes = VkDeviceSize(m_extent.width) * m_extent.height * 4;
		if (m_readback.size < bytes)
			m_readback.create(m_dev, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
		VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		const VkImage drawn = m_drawingAside ? m_aside : m_images[m_image];
		b.image = drawn;
		b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		// the offscreen image leaves its pass as a transfer source already;
		// there the barrier only orders the copy after the drawing
		const VkImageLayout shown = m_offscreen || m_drawingAside ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
			: VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
		b.oldLayout = shown;
		b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
			0, nullptr, 0, nullptr, 1, &b);
		VkBufferImageCopy region{};
		region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.imageExtent = { m_extent.width, m_extent.height, 1 };
		vkCmdCopyImageToBuffer(f.cmd, drawn, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_readback.buffer, 1, &region);
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.newLayout = shown;
		b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		b.dstAccessMask = 0;
		vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
			0, nullptr, 0, nullptr, 1, &b);
		m_readbackW = m_extent.width;
		m_readbackH = m_extent.height;
	}
	if (m_timing && m_timestamps)
		vkCmdWriteTimestamp(f.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_timestamps, 1);
	vkEndCommandBuffer(f.cmd);
	const auto handedOver = std::chrono::steady_clock::now();

	VkPipelineStageFlags wait = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	si.commandBufferCount = 1;
	si.pCommandBuffers = &f.cmd;
	VkResult r = VK_SUCCESS;
	if (m_offscreen || m_drawingAside) {
		// nothing to wait for and nothing to present: the queue keeps the
		// frames, which share the one image, in order
		vkQueueSubmit(m_dev.queue, 1, &si, f.fence);
	} else {
		si.waitSemaphoreCount = 1;
		si.pWaitSemaphores = &f.imageAvailable;
		si.pWaitDstStageMask = &wait;
		si.signalSemaphoreCount = 1;
		si.pSignalSemaphores = &m_renderFinished[m_image];
		vkQueueSubmit(m_dev.queue, 1, &si, f.fence);

		VkPresentInfoKHR pi{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
		pi.waitSemaphoreCount = 1;
		pi.pWaitSemaphores = &m_renderFinished[m_image];
		pi.swapchainCount = 1;
		pi.pSwapchains = &m_swapchain;
		pi.pImageIndices = &m_image;
		r = vkQueuePresentKHR(m_dev.queue, &pi);
	}

	if (m_timing) {
		vkWaitForFences(m_dev.device, 1, &f.fence, VK_TRUE, UINT64_MAX);
		m_gpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - handedOver).count();
		uint64_t ticks[2] = {};
		m_gpuClock = m_timestamps && vkGetQueryPoolResults(m_dev.device, m_timestamps, 0, 2, sizeof(ticks), ticks, sizeof(uint64_t),
			VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
		// a clock that says more than the whole wait, or nothing, is not one
		// to go by
		const double measured = m_gpuClock ? double(ticks[1] - ticks[0]) * m_timestampMs : 0.0;
		m_gpuClock = m_gpuClock && ticks[1] > ticks[0] && measured <= m_gpuMs;
		if (m_gpuClock) m_gpuMs = measured;
	}
	if (capture) {
		vkWaitForFences(m_dev.device, 1, &f.fence, VK_TRUE, UINT64_MAX);
		m_readbackValid = true;
	}
	if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR)
		recreateSwapchain();
	m_frame = (m_frame + 1) % kFramesInFlight;
}

bool Context::readPixels(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h)
{
	if (!m_readbackValid)
		return false;
	w = m_readbackW;
	h = m_readbackH;
	rgba.resize(size_t(w) * h * 4);
	const uint8_t* src = static_cast<const uint8_t*>(m_readback.mapped);
	const bool bgra = m_format == VK_FORMAT_B8G8R8A8_UNORM || m_format == VK_FORMAT_B8G8R8A8_SRGB;
	for (size_t i = 0; i < size_t(w) * h; ++i) {
		rgba[i * 4 + 0] = src[i * 4 + (bgra ? 2 : 0)];
		rgba[i * 4 + 1] = src[i * 4 + 1];
		rgba[i * 4 + 2] = src[i * 4 + (bgra ? 0 : 2)];
		rgba[i * 4 + 3] = 255;
	}
	return true;
}

void Context::waitIdle() const
{
	if (m_dev.device)
		vkDeviceWaitIdle(m_dev.device);
}

void Context::shutdown()
{
	if (!m_instance)
		return;
	if (m_dev.device) {
		vkDeviceWaitIdle(m_dev.device);
		m_readback.destroy(m_dev);
		destroySwapchain();
		if (m_swapchain) vkDestroySwapchainKHR(m_dev.device, m_swapchain, nullptr);
		m_swapchain = VK_NULL_HANDLE;
		for (Frame& f : m_frames) {
			if (f.fence) vkDestroyFence(m_dev.device, f.fence, nullptr);
			if (f.imageAvailable) vkDestroySemaphore(m_dev.device, f.imageAvailable, nullptr);
			f = Frame{};
		}
		if (m_timestamps) vkDestroyQueryPool(m_dev.device, m_timestamps, nullptr);
		m_timestamps = VK_NULL_HANDLE;
		m_timing = false;
		if (m_pool) vkDestroyCommandPool(m_dev.device, m_pool, nullptr);
		if (m_dev.uploadPool) vkDestroyCommandPool(m_dev.device, m_dev.uploadPool, nullptr);
		if (m_renderPass) vkDestroyRenderPass(m_dev.device, m_renderPass, nullptr);
		if (m_asidePass) vkDestroyRenderPass(m_dev.device, m_asidePass, nullptr);
		m_asidePass = VK_NULL_HANDLE;
		vkDestroyDevice(m_dev.device, nullptr);
	}
	if (m_surface) vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
	if (m_messenger) {
		auto destroy = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT");
		if (destroy) destroy(m_instance, m_messenger, nullptr);
	}
	vkDestroyInstance(m_instance, nullptr);
	m_instance = VK_NULL_HANDLE;
	m_dev = Device{};
}

} // namespace fx::vk
