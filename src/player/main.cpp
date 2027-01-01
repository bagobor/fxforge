// fxplay: plays an .fxeffect with no editor around it.
//
// In a window it is a viewer (orbit with the mouse, Space to pause); with
// --headless it draws to an offscreen image and needs no display. Either way
// it can save a still, a contact sheet of the effect over time, or a video
// with sound, and report what it did as JSON: the way for scripts and AI
// agents to see an effect.
//
// See usage() below for the options.

#define VK_ENABLE_BETA_EXTENSIONS

#include "core/assets.h"
#include "core/audio.h"
#include "core/cost.h"
#include "core/inspect.h"
#include "core/parameters.h"
#include "core/player.h"
#include "core/serialize.h"
#include "core/video.h"
#include "render/viewport_renderer.h"
#include "render/vk_context.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;
using fx::inspect::tidy;
using Clock = std::chrono::steady_clock;

namespace {

void usage()
{
	std::cout <<
		"usage: fxplay effect.fxeffect [options]\n"
		"\n"
		"With no output option it opens a window and plays the effect:\n"
		"  drag orbits, right-drag pans, the wheel zooms; Space play/pause, R restart,\n"
		"  N next stage, Left/Right step, F frame the effect, G grid, Esc quit.\n"
		"\n"
		"outputs (the run ends when they are written):\n"
		"  --screenshot F.png     a still at --time\n"
		"  --sheet F.png          a contact sheet: frames over time in one picture\n"
		"      --times \"0,0.5,1\"    which times, or\n"
		"      --count N            N evenly spread frames (default 8)\n"
		"      --columns N          frames per row (default: a square-ish grid)\n"
		"  --stills DIR           the frames of a sheet as files, without labels:\n"
		"                         DIR/still_00.png and on\n"
		"  --record OUT           a video, played at a fixed frame rate:\n"
		"                         OUT.mov (built in, with sound), OUT.mp4/.webm/.gif\n"
		"                         (through ffmpeg), a folder or f_%04d.png (PNG frames)\n"
		"      --fps N              frames per second (default 30)\n"
		"      --quality Q          JPEG quality of the .mov, 1..100 (default 92)\n"
		"  --cost                 play --from for --duration and report, with --json,\n"
		"                         what it takes: GPU and CPU time, particles, draw\n"
		"                         calls, triangles, how often sprites cover the picture\n"
		"      --fps N              frames per second it is played at (default 60)\n"
		"  --frames N             just draw N frames (a smoke test)\n"
		"\n"
		"what to play:\n"
		"  --time T               where a still is taken (default: the middle)\n"
		"  --from T --duration S  the span of a sheet or a video (default: all of it)\n"
		"  --stage N              start a video at stage N (from 0)\n"
		"  --hold-stages          keep looping stages going round in a video; by\n"
		"                         default each plays one lap and moves on\n"
		"  --set NAME=VALUE       give a parameter of the effect a value: a number, or\n"
		"                         #rrggbb or r,g,b for a colour (can be repeated)\n"
		"  --loop / --once        make the effect loop or not, whatever its file says\n"
		"\n"
		"the view:\n"
		"  --headless             no window: draw offscreen (needs no display)\n"
		"  --width W --height H   pixels (default 1280x720; 480x270 for a sheet)\n"
		"  --camera \"X Y Z D YAW PITCH\"  look at X Y Z from D away, angles in degrees\n"
		"  --yaw A --pitch A      angles only; the effect is still framed\n"
		"  --zoom F               move the framed camera closer (F > 1) or away\n"
		"  --no-grid              hide the ground grid\n"
		"  --renderer NAME        vsd (the default) or classic\n"
		"  --physics cpu|gpu      where dynamic and fluid particles are solved (the\n"
		"                         default is gpu; cpu is what bakes and exports use)\n"
		"\n"
		"other:\n"
		"  --watch                reload the effect when its file changes (window only)\n"
		"  --mute                 no sound, also not in a video\n"
		"  --json                 print one JSON object describing the run on stdout\n"
		"  --validation           enable the Vulkan validation layers\n"
		"  -h, --help\n"
		"\n"
		"exit codes: 0 done, 1 something failed, 2 bad arguments\n";
}

struct Options {
	std::string effect;
	std::string screenshot, sheet, stills, record;
	std::string assets;	///< where the effect's files are looked up; its own folder when empty
	std::vector<float> times;
	int count = 8, columns = 0;
	int fps = 0, quality = 92;	///< 0: 60 for the cost, 30 for a video
	bool cost = false;
	int frames = 0;
	float time = -1.f, from = 0.f, duration = -1.f;
	int stage = -1;
	bool holdStages = false;
	std::vector<std::pair<std::string, std::string>> parameters;	///< values from --set
	int loop = -1;	///< -1 as the file says, 0 once, 1 loop
	bool headless = false;
	int width = 0, height = 0;
	bool camera = false;
	glm::vec3 cameraTarget{ 0.f };
	float cameraDistance = 7.f, cameraYaw = 35.f, cameraPitch = 22.f;
	bool yawSet = false, pitchSet = false;
	float zoom = 1.f;
	bool grid = true;
	std::string renderer;
	bool physicsOnCpu = false;
	bool watch = false, mute = false, jsonOut = false, validation = false;

	bool timed() const { return !screenshot.empty() || !sheet.empty() || !stills.empty() || cost || !record.empty() || frames > 0; }
};

class Player {
public:
	explicit Player(const Options& o) : m_o(o) {}
	~Player() { shutdown(); }

	int run();

	void onCursor(double x, double y);
	void onButton(int button, int action);
	void onScroll(double dy);
	void onKey(int key, int action, int mods);

private:
	bool init(std::string& error);
	void shutdown();
	bool load(std::string& error);
	void measureEffect();
	void frameEffect();
	bool draw(bool capture, bool effect = true);
	bool doCost();
	bool still(float t, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);
	/// Progress lines; with --json the report says it all.
	void info(const std::string& line) const
	{
		if (!m_o.jsonOut) std::cout << line << "\n";
	}
	void fail(const std::string& message)
	{
		std::cerr << "fxplay: " << message << "\n";
		m_errors.push_back(message);
	}
	bool doScreenshot();
	bool sheetFrames(std::vector<fx::SheetFrame>& frames, json& times, json& particles);
	bool doSheet();
	bool doStills();
	bool doRecord();
	void interactive();
	void reloadIfChanged();
	void title();

	Options m_o;
	GLFWwindow* m_window = nullptr;
	bool m_glfw = false;
	fx::vk::Context m_ctx;
	bool m_ctxReady = false;
	std::unique_ptr<fx::ViewportRenderer> m_renderer;
	fx::AssetCache m_assets;
	fx::AudioEngine m_audio;
	fx::EffectPlayer m_player;
	fx::EffectPlayer::Solve m_solve = fx::EffectPlayer::Solve::Here;
	fx::Effect m_effect;
	fx::RenderList m_list, m_preload;
	fx::OrbitCamera m_camera;
	glm::vec3 m_boundsMin{ -1.f, 0.f, -1.f }, m_boundsMax{ 1.f, 2.f, 1.f };	///< what the effect draws, over its length
	bool m_grid = true;
	size_t m_maxParticles = 0;
	Clock::time_point m_recorded;	///< when the last frame was ready for the GPU
	json m_outputs = json::array();
	json m_events = json::array();
	std::vector<std::string> m_errors;

	// window input
	glm::vec2 m_mouse{ 0.f };
	int m_drag = -1;
	fs::file_time_type m_fileTime{};
	fs::file_time_type m_failedTime{};	///< of the file a reload last failed on
	double m_lastCheck = 0.0;
	std::string m_title;
};

Player* playerOf(GLFWwindow* w) { return static_cast<Player*>(glfwGetWindowUserPointer(w)); }

bool Player::load(std::string& error)
{
	fx::Effect e;
	if (!fx::loadEffect(m_o.effect, e, error))
		return false;
	if (m_o.loop >= 0)
		e.loop = m_o.loop == 1;
	for (const auto& [name, value] : m_o.parameters)
		if (!fx::setParameterValue(e, name, value, error))
			return false;
	m_effect = std::move(e);
	std::error_code ec;
	m_fileTime = fs::last_write_time(m_o.effect, ec);
	return true;
}

bool Player::init(std::string& error)
{
	if (!load(error))
		return false;

	// A sheet's frames are small unless a size was asked for.
	int width = m_o.width, height = m_o.height;
	if (width <= 0 || height <= 0) {
		const bool small = !m_o.sheet.empty() || !m_o.stills.empty();
		width = small ? 480 : 1280;
		height = small ? 270 : 720;
	}

	if (m_o.headless) {
		if (!m_ctx.initOffscreen(uint32_t(width), uint32_t(height), m_o.validation, error))
			return false;
	} else {
		glfwInitVulkanLoader(vkGetInstanceProcAddr);
		if (!glfwInit()) {
			error = "GLFW could not start (no display? try --headless)";
			return false;
		}
		m_glfw = true;
		glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
		if (m_o.timed()) {
			// a timed run neither takes the focus nor listens to the keyboard
			glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
			glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
#ifdef GLFW_SCALE_FRAMEBUFFER
			// and its pictures are the size asked for, in pixels, as they
			// are offscreen: not doubled on a retina display
			glfwWindowHint(GLFW_SCALE_FRAMEBUFFER, GLFW_FALSE);
#endif
		}
		m_window = glfwCreateWindow(width, height, "FX Forge player", nullptr, nullptr);
		if (!m_window) {
			error = "could not open a window (try --headless)";
			return false;
		}
		glfwSetWindowUserPointer(m_window, this);
		if (!m_o.timed()) {
			glfwSetCursorPosCallback(m_window, [](GLFWwindow* w, double x, double y) { playerOf(w)->onCursor(x, y); });
			glfwSetMouseButtonCallback(m_window, [](GLFWwindow* w, int b, int a, int) { playerOf(w)->onButton(b, a); });
			glfwSetScrollCallback(m_window, [](GLFWwindow* w, double, double dy) { playerOf(w)->onScroll(dy); });
			glfwSetKeyCallback(m_window, [](GLFWwindow* w, int k, int, int a, int m) { playerOf(w)->onKey(k, a, m); });
		}
		if (!m_ctx.init(m_window, !m_o.timed(), m_o.validation, error))
			return false;
	}
	m_ctxReady = true;

	m_renderer = fx::createViewportRenderer(m_o.renderer, error);
	if (!m_renderer)
		return false;
	if (!m_renderer->init(m_ctx, error)) {
		if (std::string(m_renderer->name()) == "classic")
			return false;
		std::cerr << "fxplay: " << m_renderer->name() << " renderer unavailable (" << error << "), using classic\n";
		m_renderer->shutdown();
		error.clear();
		m_renderer = fx::createViewportRenderer("classic", error);
		if (!m_renderer || !m_renderer->init(m_ctx, error))
			return false;
	}
	if (m_renderer->solvesParticles() && !m_o.physicsOnCpu)
		m_solve = fx::EffectPlayer::Solve::Renderer;
	m_player.setSolve(m_solve);

	// A video's sound is mixed offline, in step with its frames; a window
	// plays through the speakers.
	const std::string kind = fx::VideoWriter::kindOf(m_o.record);
	if (!m_o.mute) {
		if (kind == "mov" || kind == "ffmpeg") m_audio.initOffline(48000);
		else if (!m_o.timed()) m_audio.init();
	}
	m_assets.setBaseDir(m_o.assets.empty() ? fx::directoryOf(m_o.effect) : m_o.assets);
#ifdef FXFORGE_SAMPLES_DIR
	m_assets.addSearchPath(FXFORGE_SAMPLES_DIR);
#endif
	m_player.bind(&m_effect, &m_assets, &m_audio);
	m_player.setEventHandler([this](const fx::FiredEvent& e) {
		m_events.push_back({ { "name", e.name }, { "time", tidy(e.time) }, { "payload", e.payload } });
		char line[256];
		std::snprintf(line, sizeof(line), "event %-12s t=%.3f %s", e.name.c_str(), double(e.time), e.payload.c_str());
		info(line);
	});
	m_grid = m_o.grid;
	measureEffect();
	frameEffect();
	return true;
}

void Player::shutdown()
{
	if (m_ctxReady) {
		m_ctx.waitIdle();
		m_player.bind(nullptr, nullptr, nullptr);
		if (m_renderer) m_renderer->shutdown();
		m_renderer.reset();
		m_ctx.shutdown();
		m_ctxReady = false;
	}
	if (m_window) glfwDestroyWindow(m_window);
	m_window = nullptr;
	if (m_glfw) glfwTerminate();
	m_glfw = false;
}

/// The box of everything the effect draws over its length. It seeks the
/// player about (which stops sounds), so it runs before playback starts and
/// when the effect is reloaded, not while it plays.
void Player::measureEffect()
{
	const float keep = m_player.time();
	glm::vec3 mn(1e30f), mx(-1e30f);
	bool any = false;
	// Meshes count whole. Of the particles, the few that fly far (sparks of
	// an explosion, say) are left out: on each axis the box holds the middle
	// 92% of them, so the camera stays on the body of the effect.
	std::vector<float> axis[3];
	float size = 0.f;
	constexpr int kSamples = 24;
	// Dynamic and fluid particles fly as free ones here: near enough for the
	// camera, and the GPU keeps where it takes them to itself.
	m_player.setSolve(fx::EffectPlayer::Solve::Nobody);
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
	m_player.setSolve(m_solve);
	m_player.seek(keep);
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

/// One view for the whole run: the camera frames everything the effect draws
/// over its length, so a sheet's frames and a video do not jump about.
void Player::frameEffect()
{
	if (m_o.camera) {
		m_camera.target = m_o.cameraTarget;
		m_camera.distance = m_o.cameraDistance;
		m_camera.yaw = m_o.cameraYaw;
		m_camera.pitch = m_o.cameraPitch;
		return;
	}
	// OrbitCamera::frame fits the box's corners; an effect is a blob inside
	// its box, so the camera can come closer than that
	m_camera.frame(m_boundsMin, m_boundsMax);
	m_camera.distance *= 0.75f;
	if (m_o.yawSet) m_camera.yaw = m_o.cameraYaw;
	if (m_o.pitchSet) m_camera.pitch = m_o.cameraPitch;
	m_camera.distance /= std::clamp(m_o.zoom, 0.05f, 20.f);
	// Exactly what the report says, so a run given that camera draws the
	// same pictures.
	for (float* v : { &m_camera.target.x, &m_camera.target.y, &m_camera.target.z, &m_camera.distance, &m_camera.yaw, &m_camera.pitch })
		*v = float(tidy(*v));
}

/// Draws the effect where the player stands, or with `effect` false only
/// the scene around it.
bool Player::draw(bool capture, bool effect)
{
	m_list.clear();
	if (effect) m_player.collect(m_list);
	m_preload.clear();
	m_player.preloadMeshes(m_preload);
	m_maxParticles = std::max(m_maxParticles, m_player.particleCount());
	if (!m_ctx.beginFrame())
		return false;
	fx::ViewportFrame vf;
	vf.list = &m_list;
	vf.assets = &m_assets;
	vf.camera = &m_camera;
	vf.preload = &m_preload;
	vf.grid = m_grid;
	vf.background = m_effect.previewBackground;
	vf.glow = m_effect.glow;
	vf.rect = VkRect2D{ { 0, 0 }, m_ctx.extent() };
	m_renderer->prepare(vf);
	const glm::vec3 bg = m_effect.previewBackground;
	m_ctx.beginPass(glm::vec4(bg, 1.f));
	m_renderer->record(m_ctx.cmd());
	m_recorded = Clock::now();
	m_ctx.endFrame(capture);
	return true;
}

/// The effect at a time, paused there. A few frames go first: a backend may
/// need them to load what the effect draws.
bool Player::still(float t, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h)
{
	m_player.pause();
	m_player.seek(t);
	for (int i = 0; i < 3; ++i)
		draw(false);
	return draw(true) && m_ctx.readPixels(rgba, w, h);
}

bool Player::doScreenshot()
{
	const float t = m_o.time >= 0.f ? m_o.time : m_effect.duration * 0.5f;
	std::vector<uint8_t> rgba;
	uint32_t w = 0, h = 0;
	if (!still(t, rgba, w, h) || !fx::writePng(m_o.screenshot, rgba, w, h)) {
		fail("could not write " + m_o.screenshot);
		return false;
	}
	m_outputs.push_back({ { "kind", "screenshot" }, { "path", m_o.screenshot }, { "time", tidy(t) }, { "width", w }, { "height", h },
		{ "particles", m_player.particleCount() } });
	info("screenshot " + m_o.screenshot + " (" + std::to_string(w) + "x" + std::to_string(h) + ")");
	return true;
}

/// Draws every frame of the sheet: the times given, or --count of them
/// spread over the span.
bool Player::sheetFrames(std::vector<fx::SheetFrame>& frames, json& times, json& particles)
{
	std::vector<float> at = m_o.times;
	const float span = m_o.duration > 0.f ? m_o.duration : std::max(0.f, m_effect.duration - m_o.from);
	if (at.empty()) {
		const int n = std::clamp(m_o.count, 1, 64);
		for (int i = 0; i < n; ++i)
			at.push_back(m_o.from + span * (float(i) + 0.5f) / float(n));
	}
	for (float t : at) {
		fx::SheetFrame f;
		if (!still(t, f.rgba, f.width, f.height)) {
			fail("could not draw the frame at " + std::to_string(t) + " s");
			return false;
		}
		char label[32];
		std::snprintf(label, sizeof(label), "%.2fs", double(t));
		f.label = label;
		frames.push_back(std::move(f));
		times.push_back(tidy(t));
		particles.push_back(m_player.particleCount());
	}
	return true;
}

bool Player::doSheet()
{
	std::vector<fx::SheetFrame> frames;
	json times = json::array(), particles = json::array();
	if (!sheetFrames(frames, times, particles))
		return false;
	std::vector<uint8_t> rgba;
	uint32_t w = 0, h = 0;
	if (!fx::composeSheet(frames, m_o.columns, rgba, w, h) || !fx::writePng(m_o.sheet, rgba, w, h)) {
		fail("could not write " + m_o.sheet);
		return false;
	}
	info("sheet " + m_o.sheet + " (" + std::to_string(times.size()) + " frames, " + std::to_string(w) + "x" + std::to_string(h) + ")");
	m_outputs.push_back({ { "kind", "sheet" }, { "path", m_o.sheet }, { "times", std::move(times) }, { "width", w }, { "height", h },
		{ "particles", std::move(particles) } });
	return true;
}

bool Player::doStills()
{
	std::vector<fx::SheetFrame> frames;
	json times = json::array(), particles = json::array(), files = json::array();
	if (!sheetFrames(frames, times, particles))
		return false;
	for (const fx::SheetFrame& f : frames) {
		char name[32];
		std::snprintf(name, sizeof(name), "still_%02zu.png", files.size());
		const std::string path = (fs::path(m_o.stills) / name).string();
		if (!fx::writePng(path, f.rgba, f.width, f.height)) {
			fail("could not write " + path);
			return false;
		}
		files.push_back(path);
	}
	info("stills " + m_o.stills + " (" + std::to_string(files.size()) + " frames)");
	m_outputs.push_back({ { "kind", "stills" }, { "path", m_o.stills }, { "files", std::move(files) }, { "times", std::move(times) },
		{ "width", frames[0].width }, { "height", frames[0].height }, { "particles", std::move(particles) } });
	return true;
}

bool Player::doRecord()
{
	float from = m_o.from;
	if (m_o.stage >= 0) {
		if (m_o.stage >= int(m_effect.stages.size())) {
			fail("the effect has no stage " + std::to_string(m_o.stage));
			return false;
		}
		from = m_effect.stages[size_t(m_o.stage)].start;
	}
	const float span = m_o.duration > 0.f ? m_o.duration : std::max(0.f, m_effect.duration - from);
	const int fps = std::clamp(m_o.fps > 0 ? m_o.fps : 30, 1, 240);
	const int total = std::max(1, int(std::lround(double(span) * fps)));
	const float dt = 1.f / float(fps);

	// the first frames only warm the renderer up
	std::vector<uint8_t> rgba;
	uint32_t w = 0, h = 0;
	if (!still(from, rgba, w, h)) {
		fail("could not draw a frame");
		return false;
	}
	fx::VideoOptions vo;
	vo.fps = fps;
	vo.quality = m_o.quality;
	vo.audioRate = m_audio.offline() ? m_audio.sampleRate() : 0;
	fx::VideoWriter video;
	std::string error;
	if (!video.open(m_o.record, w, h, vo, error)) {
		fail(error);
		return false;
	}
	const std::string kind = video.kind();
	const bool sound = video.takesAudio();
	std::vector<float> mix;
	uint64_t mixed = 0;

	m_events.clear();
	m_player.seek(from);
	m_player.play();
	for (int f = 0; f < total; ++f) {
		if (f > 0) {
			// a looping stage plays one lap, then the next stage starts
			if (m_o.holdStages) m_player.advance(dt);
			else m_player.advanceOnce(dt);
		}
		if (!draw(true) || !m_ctx.readPixels(rgba, w, h) || !video.addFrame(rgba)) {
			fail("could not record frame " + std::to_string(f));
			video.cancel();	// no half a video left looking like a whole one
			return false;
		}
		if (sound) {
			const uint64_t upTo = uint64_t(f + 1) * vo.audioRate / uint64_t(fps);
			const size_t want = size_t(upTo - mixed);
			mix.assign(want * 2, 0.f);
			m_audio.render(mix.data(), want);
			video.addAudio(mix.data(), want);
			mixed = upTo;
		}
	}
	m_player.pause();
	const size_t frames = video.frames();
	if (!video.close(error)) {
		fail(error);
		return false;
	}
	m_outputs.push_back({ { "kind", "video" }, { "path", m_o.record }, { "format", kind }, { "frames", frames }, { "fps", fps },
		{ "from", tidy(from) }, { "seconds", double(frames) / fps }, { "width", w }, { "height", h }, { "sound", sound } });
	info("video " + m_o.record + " (" + std::to_string(frames) + " frames at " + std::to_string(fps) + " fps, "
		+ std::to_string(w) + "x" + std::to_string(h) + (sound ? ", with sound)" : ", no sound)"));
	return true;
}

// ---------------------------------------------------------------------------
// the window
// ---------------------------------------------------------------------------

void Player::title()
{
	char buf[256];
	const int stage = m_player.stage();
	std::string where;
	if (stage >= 0) where = "  [" + m_effect.stages[size_t(stage)].name + "]";
	std::snprintf(buf, sizeof(buf), "%s  %.2f / %.2f s%s%s  %zu particles", m_effect.name.c_str(), double(m_player.time()),
		double(m_effect.duration), where.c_str(), m_player.playing() ? "" : "  (paused)", m_player.particleCount());
	if (m_title != buf) {
		m_title = buf;
		glfwSetWindowTitle(m_window, buf);
	}
}

void Player::reloadIfChanged()
{
	const double now = glfwGetTime();
	if (now - m_lastCheck < 0.25)
		return;
	m_lastCheck = now;
	std::error_code ec;
	const auto t = fs::last_write_time(m_o.effect, ec);
	if (ec || t == m_fileTime)
		return;
	const float at = m_player.time();
	const bool playing = m_player.playing();
	std::string error;
	// the player holds a pointer to the effect: it is replaced in place
	if (!load(error)) {
		// It may have been read half-written, and its time need not change
		// when the rest arrives: keep trying, and say so once.
		if (t != m_failedTime) std::cerr << "fxplay: reload failed: " << error << "\n";
		m_failedTime = t;
		return;
	}
	m_assets.clear();
	m_player.reset();
	measureEffect();	// for F; the view itself stays where the user put it
	m_player.seek(std::min(at, m_effect.duration));
	if (playing) m_player.play();
	info("reloaded " + m_o.effect);
}

void Player::interactive()
{
	m_player.seek(m_o.time >= 0.f ? m_o.time : 0.f);
	if (m_o.stage >= 0) m_player.seekStage(m_o.stage);
	m_player.play();
	double last = glfwGetTime();
	while (!glfwWindowShouldClose(m_window)) {
		glfwPollEvents();
		const double now = glfwGetTime();
		const float dt = std::min(float(now - last), 0.1f);
		last = now;
		if (m_o.watch) reloadIfChanged();
		m_player.advance(dt);
		draw(false);
		title();
	}
}

void Player::onCursor(double x, double y)
{
	const glm::vec2 p{ float(x), float(y) };
	const glm::vec2 d = p - m_mouse;
	m_mouse = p;
	int w = 0, h = 0;
	glfwGetWindowSize(m_window, &w, &h);
	if (m_drag == GLFW_MOUSE_BUTTON_LEFT) m_camera.orbit(d.x, d.y);
	else if (m_drag >= 0) m_camera.pan(d.x, d.y, float(h));
}

void Player::onButton(int button, int action)
{
	if (action == GLFW_PRESS && m_drag < 0) m_drag = button;
	else if (action == GLFW_RELEASE && button == m_drag) m_drag = -1;
}

void Player::onScroll(double dy) { m_camera.zoom(float(dy)); }

void Player::onKey(int key, int action, int mods)
{
	if (action == GLFW_RELEASE)
		return;
	switch (key) {
	case GLFW_KEY_ESCAPE: glfwSetWindowShouldClose(m_window, GLFW_TRUE); break;
	case GLFW_KEY_SPACE:
		if (m_player.playing()) m_player.pause();
		else {
			if (!m_effect.loop && m_player.time() >= m_effect.duration - 1e-4f) m_player.seek(0.f);
			m_player.play();
		}
		break;
	case GLFW_KEY_R:
	case GLFW_KEY_HOME:
		m_player.seek(0.f);
		m_player.play();
		break;
	case GLFW_KEY_N:
		if (action == GLFW_PRESS) m_player.nextStage();
		break;
	case GLFW_KEY_F: frameEffect(); break;
	case GLFW_KEY_G:
		if (action == GLFW_PRESS) m_grid = !m_grid;
		break;
	case GLFW_KEY_LEFT:
	case GLFW_KEY_RIGHT: {
		const float step = (mods & GLFW_MOD_SHIFT) ? 0.25f : 1.f / 30.f;
		m_player.pause();
		m_player.seek(std::clamp(m_player.time() + (key == GLFW_KEY_LEFT ? -step : step), 0.f, m_effect.duration));
		break;
	}
	default: break;
	}
}

namespace {

double median(std::vector<double> v)
{
	if (v.empty()) return 0.0;
	std::nth_element(v.begin(), v.begin() + ptrdiff_t(v.size() / 2), v.end());
	return v[v.size() / 2];
}

/// {mean, p95, max, at}: `at` is the time of the largest.
json spread(const std::vector<double>& v, const std::vector<double>& times)
{
	std::vector<double> sorted = v;
	std::sort(sorted.begin(), sorted.end());
	double sum = 0.0;
	for (double x : v) sum += x;
	const size_t top = size_t(std::max_element(v.begin(), v.end()) - v.begin());
	return { { "mean", tidy(sum / double(v.size())) }, { "p95", tidy(sorted[std::min(v.size() - 1, v.size() * 95 / 100)]) },
		{ "max", tidy(v[top]) }, { "at", tidy(times[top]) } };
}

double msSince(Clock::time_point from, Clock::time_point to = Clock::now())
{
	return std::chrono::duration<double, std::milli>(to - from).count();
}

} // namespace

bool Player::doCost()
{
	const float span = m_o.duration > 0.f ? m_o.duration : std::max(0.f, m_effect.duration - m_o.from);
	const int fps = std::clamp(m_o.fps > 0 ? m_o.fps : 60, 1, 240);
	const int total = std::clamp(int(std::lround(double(span) * fps)), 1, 3600);
	const float dt = 1.f / float(fps);
	const size_t n = size_t(total);

	// Before the first timed frame the scene has loaded what it needs and
	// the GPU has had the work to speed up.
	m_player.pause();
	m_player.seek(m_o.from);
	m_ctx.setTiming(true);
	for (int i = 0; i < 4; ++i)
		if (!draw(false)) {
			fail("could not draw a frame");
			return false;
		}
	for (const auto from = Clock::now(); msSince(from) < 300.0;) draw(false, false);

	// The scene without the effect is timed in turn with it. A GPU runs
	// slower when it has little to do, by a factor of two and more, and the
	// scene's own time says how fast it ran at that moment. Whatever else the
	// machine does only adds time, so the effect plays more than once and
	// each frame keeps its shortest.
	std::vector<std::vector<double>> whole, alone;	// of each lap
	std::vector<double> gpu(n, 1e9), cpu(n, 1e9), particles(n), draws(n), fill(n), overdraw(n), triangles(n), times(n);
	std::map<uint32_t, fx::TrackCost> tracks;	// the most of each
	fx::AssetCost files;
	auto count = [&](size_t f) {
		fx::FillView view;
		view.view = m_camera.view();
		view.fov = m_camera.fov;
		view.aspect = float(m_ctx.extent().width) / float(m_ctx.extent().height);
		view.nearZ = m_camera.nearZ;
		const fx::FrameCost c = fx::frameCost(m_list, view);
		files.add(m_list, m_assets);
		times[f] = m_o.from + double(f) * dt;
		particles[f] = double(m_player.particleCount());
		draws[f] = double(m_renderer->drawCalls());
		fill[f] = c.fill;
		overdraw[f] = c.overdraw;
		triangles[f] = double(c.triangles);
		for (const auto& [id, t] : c.tracks) {
			fx::TrackCost& p = tracks[id];
			p.fill = std::max(p.fill, t.fill);
			p.particles = std::max(p.particles, t.particles);
			p.triangles = std::max(p.triangles, t.triangles);
			p.fillUnknown = p.fillUnknown || t.fillUnknown;
		}
	};
	bool clock = true;
	int laps = 0;
	const auto start = Clock::now();
	for (; laps < 3 && (laps < 2 || msSince(start) < 5000.0); ++laps) {
		m_player.seek(m_o.from);
		draw(false);	// takes what the seek left to do
		m_player.play();
		whole.emplace_back(n);
		alone.emplace_back(n);
		for (size_t f = 0; f < n; ++f) {
			const auto began = Clock::now();
			if (f > 0) m_player.advanceOnce(dt);
			if (!draw(false)) {
				fail("could not draw frame " + std::to_string(f));
				return false;
			}
			cpu[f] = std::min(cpu[f], msSince(began, m_recorded));
			whole.back()[f] = m_ctx.gpuMs();
			clock = clock && m_ctx.gpuClock();
			if (laps == 0) count(f);
			draw(false, false);
			alone.back()[f] = m_ctx.gpuMs();
		}
	}
	// Every time as it would be at the speed the GPU reached: the scene's
	// at its shorter times, without the few that are shorter by chance.
	std::vector<double> sorted;
	for (const auto& lap : alone) sorted.insert(sorted.end(), lap.begin(), lap.end());
	std::sort(sorted.begin(), sorted.end());
	const double scene = sorted[sorted.size() / 5];
	json lapTimes = json::array();
	for (int lap = 0; lap < laps; ++lap) {
		std::vector<double> own(n);
		for (size_t f = 0; f < n; ++f) {
			// around the frame, so one that was held up does not count
			std::vector<double> near;
			for (size_t k = f >= 3 ? f - 3 : 0; k <= f + 3 && k < n; ++k) near.push_back(alone[size_t(lap)][k]);
			own[f] = std::max(0.0, whole[size_t(lap)][f] * scene / std::max(median(near), 1e-6) - scene);
			gpu[f] = std::min(gpu[f], own[f]);
		}
		lapTimes.push_back(spread(own, times)["p95"]);
	}

	// What each track adds at the frame that takes longest, drawn on its own.
	const size_t worst = size_t(std::max_element(gpu.begin(), gpu.end()) - gpu.begin());
	m_player.pause();
	m_player.seek(float(times[worst]));

	// The scene above glows as the effect does, so what the glow itself takes
	// is still missing. Turning it on or off makes new pipelines: the scene is
	// drawn in runs of each kind, with the effect in turn to keep the GPU busy.
	double plain = scene, glow = 0.0;
	if (m_effect.glow.on()) {
		const float strength = m_effect.glow.strength;
		std::vector<double> lit, unlit;
		for (int run = 0; run < 8; ++run) {
			m_effect.glow.strength = run % 2 ? strength : 0.f;
			for (int i = 0; i < 24; ++i) {
				draw(false);
				draw(false, false);
				if (i >= 4) (run % 2 ? lit : unlit).push_back(m_ctx.gpuMs());
			}
		}
		m_effect.glow.strength = strength;
		std::sort(lit.begin(), lit.end());
		std::sort(unlit.begin(), unlit.end());
		plain = unlit[unlit.size() / 5];
		glow = std::max(0.0, lit[lit.size() / 5] - plain);
		for (double& ms : gpu) ms += glow;
		for (json& ms : lapTimes) ms = ms.get<double>() + glow;
	}
	std::vector<double> relative(n);
	for (size_t f = 0; f < n; ++f) relative[f] = gpu[f] / std::max(plain, 1e-6);

	json perTrack = json::array();
	const std::vector<uint32_t> solo = m_player.viewSolo();
	for (const fx::Track& t : m_effect.tracks) {
		const auto found = tracks.find(t.id);
		if (found == tracks.end()) continue;
		const fx::TrackCost& c = found->second;
		m_player.setViewSolo({ t.id });
		std::vector<double> with, without;
		for (int i = 0; i < 10; ++i) {
			draw(false);
			if (i >= 2) with.push_back(m_ctx.gpuMs());
			draw(false, false);
			if (i >= 2) without.push_back(m_ctx.gpuMs());
		}
		json row = { { "track", t.name }, { "gpuMsAtWorst", tidy(std::max(0.0, (median(with) / std::max(median(without), 1e-6) - 1.0) * scene)) }, { "particles", c.particles }, { "fill", tidy(c.fill) },
			{ "triangles", c.triangles } };
		if (c.fillUnknown) row["fill"] = nullptr;
		perTrack.push_back(std::move(row));
	}
	m_player.setViewSolo(solo);
	m_ctx.setTiming(false);

	json unknown = json::array();
	for (const json& row : perTrack)
		if (row["fill"].is_null()) unknown.push_back(row["track"]);
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(m_ctx.device().physical, &props);
	json out = { { "kind", "cost" }, { "gpu", props.deviceName }, { "gpuClock", clock ? "timestamps" : "wait" }, { "width", m_ctx.extent().width },
		{ "height", m_ctx.extent().height }, { "from", tidy(m_o.from) }, { "seconds", tidy(double(n) * dt) }, { "fps", fps }, { "frames", n },
		{ "gpuMsOfLaps", std::move(lapTimes) }, { "sceneGpuMs", tidy(plain) }, { "gpuMs", spread(gpu, times) },
		{ "gpuRelative", spread(relative, times) }, { "cpuMs", spread(cpu, times) },
		{ "particles", spread(particles, times) }, { "drawCalls", spread(draws, times) }, { "triangles", spread(triangles, times) },
		{ "fill", spread(fill, times) }, { "overdraw", spread(overdraw, times) },
		{ "textureMB", tidy(double(files.textureBytes()) / 1048576.0) }, { "modelMB", tidy(double(files.modelBytes()) / 1048576.0) },
		{ "tracks", std::move(perTrack) } };
	if (m_effect.glow.on()) out["glowGpuMs"] = tidy(glow);
	if (!unknown.empty()) out["fillLeavesOut"] = std::move(unknown);
	info("cost: " + std::to_string(out["gpuMs"]["p95"].get<double>()) + " ms GPU, " + std::to_string(out["cpuMs"]["p95"].get<double>())
		+ " ms CPU (95th percentile of " + std::to_string(n) + " frames)");
	m_outputs.push_back(std::move(out));
	return true;
}

int Player::run()
{
	std::string error;
	bool ok = init(error);
	if (!ok) {
		fail(error);
	} else if (!m_o.timed()) {
		interactive();
	} else {
		if (!m_o.screenshot.empty()) ok = doScreenshot() && ok;
		if (!m_o.sheet.empty()) ok = doSheet() && ok;
		if (!m_o.stills.empty()) ok = doStills() && ok;
		if (!m_o.record.empty()) ok = doRecord() && ok;
		if (m_o.cost) ok = doCost() && ok;
		if (m_o.frames > 0) {
			m_player.seek(std::max(m_o.time, 0.f));
			m_player.play();
			for (int i = 0; i < m_o.frames; ++i) {
				if (i) m_player.advance(1.f / 60.f);
				ok = draw(false) && ok;
			}
			info("drew " + std::to_string(m_o.frames) + " frames");
		}
	}

	if (m_o.jsonOut) {
		json problems = json::array();
		for (const auto& [id, message] : m_player.problems()) {
			const fx::Track* t = m_effect.find(id);
			problems.push_back({ { "track", t ? t->name : std::string("?") }, { "message", message } });
		}
		json out = { { "ok", ok }, { "effect", m_o.effect }, { "outputs", m_outputs }, { "events", m_events },
			{ "problems", problems }, { "errors", m_errors } };
		if (m_ctxReady) {
			out["name"] = m_effect.name;
			out["duration"] = tidy(m_effect.duration);
			out["renderer"] = m_renderer ? m_renderer->name() : "";
			out["headless"] = m_ctx.offscreen();
			out["maxParticles"] = m_maxParticles;
			out["camera"] = { { "target", { tidy(m_camera.target.x), tidy(m_camera.target.y), tidy(m_camera.target.z) } },
				{ "distance", tidy(m_camera.distance) }, { "yaw", tidy(m_camera.yaw) }, { "pitch", tidy(m_camera.pitch) } };
		}
		std::cout << out.dump(2) << "\n";
	}
	shutdown();
	return ok ? 0 : 1;
}

bool number(const char* text, float& out)
{
	char* end = nullptr;
	out = std::strtof(text, &end);
	return end != text && *end == '\0' && std::isfinite(out);
}

} // namespace

int main(int argc, char** argv)
{
	Options o;
	auto bad = [](const std::string& message) {
		std::cerr << "fxplay: " << message << " (see fxplay --help)\n";
		return 2;
	};
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		auto next = [&]() -> const char* {
			if (i + 1 >= argc) {
				std::cerr << "fxplay: " << a << " needs a value\n";
				std::exit(2);
			}
			return argv[++i];
		};
		auto real = [&](float& out) {
			const char* v = next();
			if (!number(v, out)) {
				std::cerr << "fxplay: " << a << " needs a number, not \"" << v << "\"\n";
				std::exit(2);
			}
		};
		auto whole = [&](int& out) {
			float f = 0.f;
			real(f);
			out = int(f);
		};
		if (a == "-h" || a == "--help") {
			usage();
			return 0;
		} else if (a == "--screenshot") o.screenshot = next();
		else if (a == "--sheet") o.sheet = next();
		else if (a == "--stills") o.stills = next();
		else if (a == "--record") o.record = next();
		else if (a == "--assets") o.assets = next();
		else if (a == "--times") {
			std::stringstream in(next());
			std::string item;
			while (std::getline(in, item, ',')) {
				float t = 0.f;
				if (!number(item.c_str(), t))
					return bad("--times takes numbers separated by commas");
				o.times.push_back(t);
				if (o.times.size() > 64)
					return bad("--times takes at most 64 times");
			}
		} else if (a == "--count") whole(o.count);
		else if (a == "--columns") whole(o.columns);
		else if (a == "--fps") whole(o.fps);
		else if (a == "--quality") whole(o.quality);
		else if (a == "--frames") whole(o.frames);
		else if (a == "--time") real(o.time);
		else if (a == "--from") real(o.from);
		else if (a == "--duration") real(o.duration);
		else if (a == "--stage") whole(o.stage);
		else if (a == "--hold-stages") o.holdStages = true;
		else if (a == "--set") {
			const std::string set = next();
			const size_t eq = set.find('=');
			if (eq == 0 || eq == std::string::npos)
				return bad("--set takes NAME=VALUE");
			o.parameters.push_back({ set.substr(0, eq), set.substr(eq + 1) });
		} else if (a == "--loop") o.loop = 1;
		else if (a == "--once") o.loop = 0;
		else if (a == "--headless") o.headless = true;
		else if (a == "--width") whole(o.width);
		else if (a == "--height") whole(o.height);
		else if (a == "--camera") {
			if (std::sscanf(next(), "%f %f %f %f %f %f", &o.cameraTarget.x, &o.cameraTarget.y, &o.cameraTarget.z,
					&o.cameraDistance, &o.cameraYaw, &o.cameraPitch) != 6)
				return bad("--camera needs \"X Y Z DIST YAW PITCH\"");
			o.camera = true;
		} else if (a == "--yaw") {
			real(o.cameraYaw);
			o.yawSet = true;
		} else if (a == "--pitch") {
			real(o.cameraPitch);
			o.pitchSet = true;
		} else if (a == "--zoom") real(o.zoom);
		else if (a == "--no-grid") o.grid = false;
		else if (a == "--renderer") o.renderer = next();
		else if (a == "--physics") {
			const std::string where = next();
			if (where != "cpu" && where != "gpu")
				return bad("--physics is cpu or gpu");
			o.physicsOnCpu = where == "cpu";
		} else if (a == "--watch") o.watch = true;
		else if (a == "--mute") o.mute = true;
		else if (a == "--cost") o.cost = true;
		else if (a == "--json") o.jsonOut = true;
		else if (a == "--validation") o.validation = true;
		else if (!a.empty() && a[0] == '-') return bad("unknown option " + a);
		else if (o.effect.empty()) o.effect = a;
		else return bad("one effect at a time: " + a);
	}
	if (o.effect.empty())
		return bad("no effect file given");
	if (o.headless && !o.timed())
		return bad("--headless needs an output: --screenshot, --sheet, --stills, --record, --cost or --frames");
	if (!o.record.empty() && fx::VideoWriter::kindOf(o.record).empty())
		return bad("--record takes .mov, .mp4, .webm, .mkv, .gif, a folder/ or frame_%04d.png");
	if (o.fps < 0 || o.fps > 240)
		return bad("--fps takes 1 to 240");
	if (o.quality < 1 || o.quality > 100)
		return bad("--quality takes 1 to 100");
	if (o.count < 1 || o.count > 64)
		return bad("--count takes 1 to 64");
	if ((o.width > 0) != (o.height > 0))
		return bad("--width and --height go together");
	if (o.width > 8192 || o.height > 8192)
		return bad("the size is limited to 8192x8192");

	Player player(o);
	return player.run();
}
