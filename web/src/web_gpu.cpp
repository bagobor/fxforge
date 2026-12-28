#include "web_gpu.h"

#include "page.h"

#include <emscripten/emscripten.h>

#include <iostream>
#include <memory>

namespace fx::web {

namespace {

Gpu gGpu;

std::string toString(wgpu::StringView view)
{
	if (!view.data) return {};
	return view.length == WGPU_STRLEN ? std::string(view.data) : std::string(view.data, view.length);
}

} // namespace

Gpu& gpu() { return gGpu; }

void requestWebGpu(std::function<void(const std::string& error)> done)
{
	auto finish = std::make_shared<std::function<void(const std::string&)>>(std::move(done));
	// ?renderer=webgl tries the WebGL 2 fallback on a browser that has WebGPU
	if (EM_ASM_INT({ return new URLSearchParams(location.search).get('renderer') === 'webgl' ? 1 : 0; })) {
		(*finish)("WebGPU skipped: the page asked for WebGL 2");
		return;
	}
	gGpu.m_instance = wgpu::CreateInstance(nullptr);
	if (!gGpu.m_instance) {
		(*finish)("this browser has no WebGPU");
		return;
	}
	wgpu::RequestAdapterOptions options{};
	options.powerPreference = wgpu::PowerPreference::HighPerformance;
	gGpu.m_instance.RequestAdapter(&options, wgpu::CallbackMode::AllowSpontaneous,
		[finish](wgpu::RequestAdapterStatus status, wgpu::Adapter adapter, wgpu::StringView message) {
			if (status != wgpu::RequestAdapterStatus::Success || !adapter) {
				(*finish)("no WebGPU adapter: " + toString(message));
				return;
			}
			gGpu.m_adapter = adapter;
			wgpu::DeviceDescriptor desc{};
			desc.label = "fxforge";
			desc.SetUncapturedErrorCallback([](const wgpu::Device&, wgpu::ErrorType type, wgpu::StringView message) {
				std::cerr << "WebGPU error (" << int(type) << "): " << toString(message) << "\n";
			});
			desc.SetDeviceLostCallback(wgpu::CallbackMode::AllowSpontaneous,
				[](const wgpu::Device&, wgpu::DeviceLostReason reason, wgpu::StringView message) {
					if (reason == wgpu::DeviceLostReason::Destroyed) return;
					std::cerr << "WebGPU device lost: " << toString(message) << "\n";
					graphicsLost();
				});
			adapter.RequestDevice(&desc, wgpu::CallbackMode::AllowSpontaneous,
				[finish](wgpu::RequestDeviceStatus status, wgpu::Device device, wgpu::StringView message) {
					if (status != wgpu::RequestDeviceStatus::Success || !device) {
						(*finish)("no WebGPU device: " + toString(message));
						return;
					}
					gGpu.m_device = device;
					gGpu.m_queue = device.GetQueue();
					(*finish)({});
				});
		});
}

wgpu::ShaderModule shaderModule(const wgpu::Device& device, const char* label, const char* wgsl)
{
	wgpu::ShaderSourceWGSL source{};
	source.code = wgsl;
	wgpu::ShaderModuleDescriptor desc{};
	desc.nextInChain = &source;
	desc.label = label;
	return device.CreateShaderModule(&desc);
}

bool Gpu::init(std::string& error)
{
	if (!m_device) {
		error = "no WebGPU device";
		return false;
	}
	wgpu::EmscriptenSurfaceSourceCanvasHTMLSelector canvas{};
	canvas.selector = "#canvas";
	wgpu::SurfaceDescriptor desc{};
	desc.nextInChain = &canvas;
	m_surface = m_instance.CreateSurface(&desc);
	if (!m_surface) {
		error = "could not make a WebGPU surface on #canvas";
		return false;
	}
	wgpu::SurfaceCapabilities caps;
	m_surface.GetCapabilities(m_adapter, &caps);
	// the browser's preferred format, as long as it is plain 8-bit
	m_format = wgpu::TextureFormat::BGRA8Unorm;
	for (size_t i = 0; i < caps.formatCount; ++i)
		if (caps.formats[i] == wgpu::TextureFormat::RGBA8Unorm || caps.formats[i] == wgpu::TextureFormat::BGRA8Unorm) {
			m_format = caps.formats[i];
			break;
		}
	return true;
}

void Gpu::configure(uint32_t width, uint32_t height)
{
	m_width = width;
	m_height = height;
	wgpu::SurfaceConfiguration config{};
	config.device = m_device;
	config.format = m_format;
	config.usage = wgpu::TextureUsage::RenderAttachment;
	config.width = width;
	config.height = height;
	config.alphaMode = wgpu::CompositeAlphaMode::Opaque;
	config.presentMode = wgpu::PresentMode::Fifo;
	m_surface.Configure(&config);

	auto target = [&](wgpu::TextureFormat format, const char* label, wgpu::Texture& tex, wgpu::TextureView& view) {
		wgpu::TextureDescriptor td{};
		td.label = label;
		td.size = { width, height, 1 };
		td.format = format;
		td.usage = wgpu::TextureUsage::RenderAttachment;
		td.sampleCount = kSamples;
		tex = m_device.CreateTexture(&td);
		view = tex.CreateView();
	};
	target(m_format, "msaa colour", m_color, m_colorView);
	target(kDepthFormat, "msaa depth", m_depth, m_depthView);
	m_backdrop = nullptr;
	m_backdropView = nullptr;
}

bool Gpu::beginFrame(uint32_t width, uint32_t height, glm::vec3 clear)
{
	if (width == 0 || height == 0) return false;
	if (width != m_width || height != m_height) configure(width, height);
	wgpu::SurfaceTexture st;
	m_surface.GetCurrentTexture(&st);
	if (st.status != wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal &&
		st.status != wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal)
		return false;
	m_canvas = st.texture.CreateView();
	m_encoder = m_device.CreateCommandEncoder();
	m_clear = clear;
	m_split = false;
	return true;
}

void Gpu::openPass(bool first)
{
	// a pass that is split keeps its samples for the second half; else they
	// are gone after the resolve, which phones do without touching memory
	const wgpu::StoreOp keep = m_split ? wgpu::StoreOp::Store : wgpu::StoreOp::Discard;
	const wgpu::LoadOp load = first ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
	wgpu::RenderPassColorAttachment color{};
	color.view = m_colorView;
	color.resolveTarget = m_split ? m_backdropView : m_canvas;
	color.loadOp = load;
	color.storeOp = keep;
	color.clearValue = { m_clear.r, m_clear.g, m_clear.b, 1.0 };
	wgpu::RenderPassDepthStencilAttachment depth{};
	depth.view = m_depthView;
	depth.depthLoadOp = load;
	depth.depthStoreOp = keep;
	depth.depthClearValue = 1.f;
	wgpu::RenderPassDescriptor rp{};
	rp.colorAttachmentCount = 1;
	rp.colorAttachments = &color;
	rp.depthStencilAttachment = &depth;
	m_pass = m_encoder.BeginRenderPass(&rp);
}

const wgpu::RenderPassEncoder& Gpu::pass()
{
	if (!m_pass && m_encoder) openPass(true);
	return m_pass;
}

void Gpu::keepBackdrop()
{
	if (!m_backdrop) {
		wgpu::TextureDescriptor td{};
		td.label = "backdrop";
		td.size = { m_width, m_height, 1 };
		td.format = m_format;
		td.usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding;
		m_backdrop = m_device.CreateTexture(&td);
		m_backdropView = m_backdrop.CreateView();
	}
	m_split = true;
}

void Gpu::takeBackdrop()
{
	if (!m_split) return;
	pass().End();
	m_split = false;
	openPass(false);
}

void Gpu::endFrame()
{
	if (!m_encoder) return;
	pass();
	takeBackdrop();	// if nobody did: only the second half reaches the canvas
	m_pass.End();
	m_pass = nullptr;
	m_canvas = nullptr;
	const wgpu::CommandBuffer commands = m_encoder.Finish();
	m_queue.Submit(1, &commands);
	m_encoder = nullptr;
}

} // namespace fx::web
