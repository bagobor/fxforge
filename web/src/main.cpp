// fxweb: the FX Forge player in a browser page. It plays one of the sample
// effects (samples/effects, packed into the page's file system at /samples)
// with an orbit camera over a ground grid, drawn with WebGPU or WebGL 2 (see
// backend.h). The page (web/index.html) picks the effect and drives playback
// through the fxweb_* functions at the bottom.
//
// Mouse: left drag orbits, right or middle drag pans, the wheel zooms.
// Keys: Space play/pause, R restart, N next stage, F frame, G grid, M sound.

#include "backend.h"
#include "web_gpu.h"

#include <core/audio.h>
#include <core/player.h>
#include <core/serialize.h>
#include <render/camera.h>
#include <render/line_vertex.h>

#include <GLFW/emscripten_glfw3.h>
#include <GLFW/glfw3.h>
#include <emscripten/emscripten.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr const char* kSamplesDir = "/samples/effects/";

class WebPlayer {
public:
	bool init(std::string& error);
	bool load(const std::string& name, std::string& error);
	void frame();
	void command(const std::string& c);
	void seek(float t);
	std::string state() const;

private:
	void measureEffect();
	void frameEffect();
	void buildGrid();
	void buildGround();
	void restart();

	static WebPlayer* of(GLFWwindow* w) { return static_cast<WebPlayer*>(glfwGetWindowUserPointer(w)); }
	void onCursor(double x, double y);
	void onButton(int button, int action);
	void onKey(int key, int action);

	GLFWwindow* m_window = nullptr;
	std::unique_ptr<fx::web::Backend> m_backend;
	fx::AudioEngine m_audio;
	bool m_audioStarted = false, m_muted = true;
	fx::AssetCache m_assets;
	fx::Effect m_effect;
	fx::EffectPlayer m_player;
	fx::RenderList m_list;
	fx::OrbitCamera m_camera;
	std::vector<fx::LineVertex> m_grid;
	std::shared_ptr<fx::Model> m_ground;
	bool m_showGrid = true;
	std::string m_name;
	glm::vec3 m_boundsMin{ -1.f, 0.f, -1.f }, m_boundsMax{ 1.f, 2.f, 1.f };
	double m_last = 0.0;
	float m_restartIn = -1.f;	///< a one-shot effect starts again after this pause
	glm::vec2 m_mouse{ 0.f };
	int m_drag = -1;
};

WebPlayer& app()
{
	static WebPlayer p;
	return p;
}

bool WebPlayer::init(std::string& error)
{
	if (!glfwInit()) {
		error = "GLFW did not start";
		return false;
	}
	glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
	glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
	m_window = glfwCreateWindow(1280, 720, "FX Forge", nullptr, nullptr);
	if (!m_window) {
		error = "no window on the canvas";
		return false;
	}
	// the canvas fills the page (index.html); the window follows its size
	if (const int r = emscripten_glfw_make_canvas_resizable(m_window, "window", nullptr); r != EMSCRIPTEN_RESULT_SUCCESS)
		std::cerr << "fxweb: the canvas does not follow the page's size (" << r << ")\n";
	glfwSetWindowUserPointer(m_window, this);
	glfwSetCursorPosCallback(m_window, [](GLFWwindow* w, double x, double y) { of(w)->onCursor(x, y); });
	glfwSetMouseButtonCallback(m_window, [](GLFWwindow* w, int b, int a, int) { of(w)->onButton(b, a); });
	glfwSetScrollCallback(m_window, [](GLFWwindow* w, double, double dy) { of(w)->m_camera.zoom(float(dy)); });
	glfwSetKeyCallback(m_window, [](GLFWwindow* w, int k, int, int a, int) { of(w)->onKey(k, a); });

	m_backend = fx::web::createBackend(error);
	if (!m_backend) return false;

	m_assets.addSearchPath("/samples");
	buildGrid();
	buildGround();
	m_last = glfwGetTime();
	return true;
}

bool WebPlayer::load(const std::string& name, std::string& error)
{
	// sample names only: letters, digits and underscores
	if (name.empty() || !std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '_'; })) {
		error = "no such sample: " + name;
		return false;
	}
	const std::string path = kSamplesDir + name + ".fxeffect";
	fx::Effect e;
	if (!fx::loadEffect(path, e, error)) return false;
	m_player.bind(nullptr, nullptr, nullptr);
	if (m_audioStarted) m_audio.stopAll();
	m_effect = std::move(e);
	m_name = name;
	m_assets.setBaseDir(fx::directoryOf(path));
	m_player.bind(&m_effect, &m_assets, m_audioStarted ? &m_audio : nullptr);
	measureEffect();
	frameEffect();
	restart();
	return true;
}

void WebPlayer::restart()
{
	m_restartIn = -1.f;
	m_player.seek(0.f);
	m_player.play();
}

/// The box of everything the effect draws over its length, as fxplay finds
/// it: meshes whole, and the middle 92% of the particles on each axis.
void WebPlayer::measureEffect()
{
	glm::vec3 mn(1e30f), mx(-1e30f);
	bool any = false;
	std::vector<float> axis[3];
	float size = 0.f;
	constexpr int kSamples = 24;
	for (int i = 0; i < kSamples; ++i) {
		m_player.seek(m_effect.duration * (float(i) + 0.5f) / float(kSamples));
		m_list.clear();
		m_player.collect(m_list);
		for (const fx::ParticleVisual& p : m_list.particles) {
			for (int k = 0; k < 3; ++k) axis[k].push_back(p.pos[k]);
			size = std::max(size, p.size);
		}
		m_list.particles.clear();
		any = fx::growBounds(m_list, mn, mx) || any;
	}
	m_player.seek(0.f);
	if (!axis[0].empty()) {
		any = true;
		for (int k = 0; k < 3; ++k) {
			std::vector<float>& v = axis[k];
			std::sort(v.begin(), v.end());
			const size_t cut = v.size() / 25;
			const float pad = std::min(size, 0.5f) * 0.5f;
			mn[k] = std::min(mn[k], v[cut] - pad);
			mx[k] = std::max(mx[k], v[v.size() - 1 - cut] + pad);
		}
	}
	if (!any) {
		mn = glm::vec3(-1.f, 0.f, -1.f);
		mx = glm::vec3(1.f, 2.f, 1.f);
	}
	m_boundsMin = mn;
	m_boundsMax = mx;
}

void WebPlayer::frameEffect()
{
	m_camera.frame(m_boundsMin, m_boundsMax);
	m_camera.distance *= 0.75f;
	// a tall, narrow page (a phone held upright) sees less across
	int w = 0, h = 0;
	glfwGetWindowSize(m_window, &w, &h);
	if (w > 0 && h > w) m_camera.distance *= std::min(float(h) / float(w), 2.f);
}

/// A 10 m ground grid, 1 m apart, brighter on the axes.
void WebPlayer::buildGrid()
{
	m_grid.clear();
	constexpr int kHalf = 10;
	const glm::vec4 line(0.32f, 0.34f, 0.40f, 0.35f), axisX(0.75f, 0.30f, 0.30f, 0.6f), axisZ(0.30f, 0.45f, 0.80f, 0.6f);
	for (int i = -kHalf; i <= kHalf; ++i) {
		const float f = float(i), e = float(kHalf);
		const glm::vec4 cx = i == 0 ? axisX : line, cz = i == 0 ? axisZ : line;
		// a hair above the ground, so the ground's depth does not hide them
		constexpr float y = 0.002f;
		m_grid.push_back({ { -e, y, f }, cx });
		m_grid.push_back({ { e, y, f }, cx });
		m_grid.push_back({ { f, y, -e }, cz });
		m_grid.push_back({ { f, y, e }, cz });
	}
}

/// The native player's ground: a dark 20 m square under the grid, lit like
/// vsd-render's ground plane. It hides whatever an effect draws below it.
void WebPlayer::buildGround()
{
	constexpr float h = 10.f;
	auto m = std::make_shared<fx::Model>();
	m->path = "<ground>";
	for (const glm::vec2 c : { glm::vec2(-h, -h), glm::vec2(h, -h), glm::vec2(h, h), glm::vec2(-h, h) }) {
		fx::ModelVertex v;
		v.pos = glm::vec3(c.x, 0.f, c.y);
		v.uv = (c / h + 1.f) * 0.5f;
		m->vertices.push_back(v);
	}
	m->indices = { 0, 2, 1, 0, 3, 2 };	// counter-clockwise from above
	fx::ModelMaterial mat;
	mat.name = "ground";
	mat.baseColor = glm::vec4(0.03f, 0.03f, 0.03f, 1.f);
	m->materials.push_back(mat);
	fx::ModelPrimitive prim;
	prim.indexCount = 6;
	prim.material = 0;
	m->meshes.push_back({ "ground", { prim } });
	fx::ModelNode node;
	node.name = "ground";
	node.mesh = 0;
	m->nodes.push_back(node);
	m->roots = { 0 };
	m->boundsMin = glm::vec3(-h, 0.f, -h);
	m->boundsMax = glm::vec3(h, 0.f, h);
	m_ground = std::move(m);
}

void WebPlayer::frame()
{
	const double now = glfwGetTime();
	const float dt = std::min(float(now - m_last), 0.1f);
	m_last = now;

	m_player.advance(dt);
	// a one-shot effect plays again after a short pause
	if (!m_effect.loop && m_player.playing() && m_player.time() >= m_effect.duration - 1e-4f && m_restartIn < 0.f)
		m_restartIn = 1.0f;
	if (m_restartIn >= 0.f) {
		m_restartIn -= dt;
		if (m_restartIn < 0.f) restart();
	}

	m_list.clear();
	m_player.collect(m_list);
	if (m_showGrid) {
		fx::MeshDraw ground;
		ground.model = m_ground;
		ground.nodes.push_back({ .node = 0, .mesh = 0 });
		m_list.meshes.insert(m_list.meshes.begin(), std::move(ground));
	}

	// The window follows the page's size. emscripten_glfw_make_canvas_resizable
	// does this too, but only from a ResizeObserver, which a page in a hidden
	// tab may not run before its first frames.
	const int pageW = EM_ASM_INT({ return window.innerWidth; }), pageH = EM_ASM_INT({ return window.innerHeight; });
	int winW = 0, winH = 0;
	glfwGetWindowSize(m_window, &winW, &winH);
	if (pageW > 0 && pageH > 0 && (pageW != winW || pageH != winH)) glfwSetWindowSize(m_window, pageW, pageH);

	int fbw = 0, fbh = 0;
	glfwGetFramebufferSize(m_window, &fbw, &fbh);
	const glm::vec3 background = m_effect.previewBackground;
	if (!m_backend->beginFrame(uint32_t(std::max(fbw, 0)), uint32_t(std::max(fbh, 0)), background)) return;
	fx::web::SceneFrame sf;
	sf.list = &m_list;
	sf.assets = &m_assets;
	sf.camera = &m_camera;
	sf.lines = m_showGrid ? &m_grid : nullptr;
	sf.background = background;
	sf.width = m_backend->width();
	sf.height = m_backend->height();
	m_backend->prepareScene(sf);
	m_backend->drawScene();
	m_backend->endFrame();
}

void WebPlayer::command(const std::string& c)
{
	if (c == "toggle") {
		if (m_player.playing()) {
			m_player.pause();
		} else {
			if (!m_effect.loop && m_player.time() >= m_effect.duration - 1e-4f) m_player.seek(0.f);
			m_player.play();
		}
	} else if (c == "restart") {
		restart();
	} else if (c == "stage") {
		m_restartIn = -1.f;
		if (!m_player.nextStage()) restart();
		m_player.play();
	} else if (c == "frame") {
		frameEffect();
	} else if (c == "grid") {
		m_showGrid = !m_showGrid;
	} else if (c == "sound") {
		// Browsers let a page make sound only after a click, so the audio
		// device opens on the first press of the sound button.
		if (!m_audioStarted) {
			m_audioStarted = m_audio.init();
			if (m_audioStarted) m_player.bind(&m_effect, &m_assets, &m_audio);
			m_muted = !m_audioStarted;
		} else {
			m_muted = !m_muted;
		}
		if (m_audioStarted) m_audio.setMasterVolume(m_muted ? 0.f : 1.f);
	}
}

void WebPlayer::seek(float t)
{
	m_restartIn = -1.f;
	m_player.seek(std::clamp(t, 0.f, m_effect.duration));
}

std::string WebPlayer::state() const
{
	nlohmann::json stages = nlohmann::json::array();
	for (const fx::Stage& s : m_effect.stages) stages.push_back({ { "name", s.name }, { "start", s.start } });
	// the browser renderer does not draw decal tracks yet; the page says so
	const bool decals = std::any_of(m_effect.tracks.begin(), m_effect.tracks.end(),
		[](const fx::Track& t) { return t.enabled && t.type() == fx::TrackType::Decal; });
	const nlohmann::json j = {
		{ "effect", m_name },
		{ "name", m_effect.name },
		{ "time", m_player.time() },
		{ "duration", m_effect.duration },
		{ "playing", m_player.playing() },
		{ "loop", m_effect.loop },
		{ "stage", m_player.stage() },
		{ "stages", stages },
		{ "particles", m_player.particleCount() },
		{ "grid", m_showGrid },
		{ "decals", decals },
		{ "sound", m_audioStarted && !m_muted },
		{ "renderer", m_backend ? m_backend->name() : "" },
		{ "camera", { { "target", { m_camera.target.x, m_camera.target.y, m_camera.target.z } },
			{ "distance", m_camera.distance }, { "yaw", m_camera.yaw }, { "pitch", m_camera.pitch } } },
	};
	return j.dump();
}

void WebPlayer::onCursor(double x, double y)
{
	const glm::vec2 p{ float(x), float(y) };
	const glm::vec2 d = p - m_mouse;
	m_mouse = p;
	int w = 0, h = 0;
	glfwGetWindowSize(m_window, &w, &h);
	if (m_drag == GLFW_MOUSE_BUTTON_LEFT) m_camera.orbit(d.x, d.y);
	else if (m_drag >= 0) m_camera.pan(d.x, d.y, float(h));
}

void WebPlayer::onButton(int button, int action)
{
	if (action == GLFW_PRESS && m_drag < 0) m_drag = button;
	else if (action == GLFW_RELEASE && button == m_drag) m_drag = -1;
}

void WebPlayer::onKey(int key, int action)
{
	if (action != GLFW_PRESS) return;
	switch (key) {
	case GLFW_KEY_SPACE: command("toggle"); break;
	case GLFW_KEY_R: command("restart"); break;
	case GLFW_KEY_N: command("stage"); break;
	case GLFW_KEY_F: command("frame"); break;
	case GLFW_KEY_G: command("grid"); break;
	case GLFW_KEY_M: command("sound"); break;
	default: return;
	}
	EM_ASM({ if (Module.stateChanged) Module.stateChanged(); });
}

} // namespace

extern "C" {

/// Plays samples/effects/NAME.fxeffect; false (and the old effect plays on)
/// when it does not load.
EMSCRIPTEN_KEEPALIVE int fxweb_load(const char* name)
{
	std::string error;
	if (app().load(name ? name : "", error)) return 1;
	std::cerr << "fxweb: " << error << "\n";
	return 0;
}

/// toggle, restart, stage, frame, grid or sound
EMSCRIPTEN_KEEPALIVE void fxweb_command(const char* c) { app().command(c ? c : ""); }

/// Jumps to effect time `t` seconds, playing or paused as before.
EMSCRIPTEN_KEEPALIVE void fxweb_seek(float t) { app().seek(t); }

/// What the page's controls show, as JSON. The text lives until the next call.
EMSCRIPTEN_KEEPALIVE const char* fxweb_state()
{
	static std::string s;
	s = app().state();
	return s.c_str();
}

}

int main()
{
	// The WebGPU device comes in a callback; the player starts there and
	// runs on after main() returns. Without one it draws with WebGL 2.
	fx::web::requestWebGpu([](const std::string& gpuError) {
		if (!gpuError.empty()) std::cerr << "fxweb: " << gpuError << "\n";
		std::string error;
		if (!app().init(error)) {
			std::cerr << "fxweb: " << error << "\n";
			EM_ASM({ if (Module.playerFailed) Module.playerFailed(); });
			return;
		}
		const int ok = EM_ASM_INT({ return Module.firstEffect ? 1 : 0; });
		std::string first = "fireball";
		if (ok) {
			char* name = (char*)EM_ASM_PTR({ return stringToNewUTF8(Module.firstEffect); });
			first = name;
			free(name);
		}
		if (!fxweb_load(first.c_str()) && first != "fireball") fxweb_load("fireball");
		emscripten_set_main_loop([] { app().frame(); }, 0, false);
		EM_ASM({ if (Module.playerStarted) Module.playerStarted(); });
	});
	return 0;
}
