#include "backend.h"

#include "scene_renderer.h"
#include "scene_renderer_gl.h"
#include "web_gl.h"
#include "web_gpu.h"

#include <emscripten/emscripten.h>

#include <iostream>

namespace fx::web {

namespace {

class WebGpuBackend : public Backend {
public:
	bool init(std::string& error) { return m_gpu.init(error) && m_scene.init(m_gpu, error); }

	const char* name() const override { return "WebGPU"; }
	bool beginFrame(uint32_t width, uint32_t height, glm::vec3 clear) override
	{
		return m_gpu.beginFrame(width, height, clear);
	}
	void prepareScene(const SceneFrame& frame) override { m_scene.prepare(frame); }
	void drawScene() override { m_scene.record(m_gpu.pass()); }
	void endFrame() override { m_gpu.endFrame(); }
	uint32_t width() const override { return m_gpu.width(); }
	uint32_t height() const override { return m_gpu.height(); }

private:
	Gpu& m_gpu = gpu();
	SceneRenderer m_scene;
};

class WebGlBackend : public Backend {
public:
	bool init(std::string& error) { return m_gl.init(error) && m_scene.init(m_gl, error); }

	const char* name() const override { return "WebGL 2"; }
	bool beginFrame(uint32_t width, uint32_t height, glm::vec3 clear) override
	{
		return m_gl.beginFrame(width, height, clear);
	}
	void prepareScene(const SceneFrame& frame) override { m_scene.prepare(frame); }
	void drawScene() override { m_scene.draw(); }
	void endFrame() override { m_gl.endFrame(); }
	uint32_t width() const override { return m_gl.width(); }
	uint32_t height() const override { return m_gl.height(); }

private:
	Gl& m_gl = gl();
	GlSceneRenderer m_scene;
};

std::unique_ptr<Backend> chosen(std::unique_ptr<Backend> b)
{
	std::cout << "fxweb: drawing with " << b->name() << "\n";
	EM_ASM({ Module.renderer = UTF8ToString($0); }, b->name());
	return b;
}

} // namespace

std::unique_ptr<Backend> createBackend(std::string& error)
{
	// requestWebGpu() has said why when there is no device
	std::string gpuError = "no WebGPU device";
	if (gpu().device()) {
		auto b = std::make_unique<WebGpuBackend>();
		if (b->init(gpuError)) return chosen(std::move(b));
		std::cerr << "fxweb: WebGPU did not start (" << gpuError << "), trying WebGL 2\n";
	}
	std::string glError;
	auto b = std::make_unique<WebGlBackend>();
	if (b->init(glError)) return chosen(std::move(b));
	error = "no WebGPU (" + gpuError + ") and no WebGL 2 (" + glError + ")";
	EM_ASM({ if (Module.noGraphics) Module.noGraphics(); });
	return nullptr;
}

} // namespace fx::web
