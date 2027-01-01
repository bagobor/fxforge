// for VkPhysicalDevicePortabilitySubsetFeaturesKHR in gamegui's header
#define VK_ENABLE_BETA_EXTENSIONS

#include "editor/editor_app.h"

#include "core/godot_export.h"
#include "core/properties.h"
#include "core/serialize.h"
#include "core/video.h"

#include <guilib/guilib.h>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#if FXFORGE_HOT_RELOAD
#include <sfx/reload.h>
#else
// Without hot reload the editor holds no reloader, but its members still
// name one: a complete, empty type lets them be destroyed.
namespace sfx {
class Reloader {};
}
#endif

#ifdef FXFORGE_NO_VULKAN
// the browser build (web/): its backend and the native viewport's ground
#include "backend.h"
#include "page.h"
#include "stage.h"

#include <GLFW/emscripten_glfw3.h>
#include <emscripten/emscripten.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;

namespace fx {

namespace {

/// "view-<name>" commands: where the camera looks from.
const std::map<std::string, gizmo::ViewAxis> kViewNames = {
	{ "front", gizmo::ViewAxis::PosZ }, { "back", gizmo::ViewAxis::NegZ },
	{ "right", gizmo::ViewAxis::PosX }, { "left", gizmo::ViewAxis::NegX },
	{ "top", gizmo::ViewAxis::PosY }, { "bottom", gizmo::ViewAxis::NegY },
};

EditorApp* appOf(GLFWwindow* w) { return static_cast<EditorApp*>(glfwGetWindowUserPointer(w)); }

const std::vector<FileFilter> kEffectFiles = { { "FX Forge effects", "fxeffect" } };

/// The user's home folder, or an empty path where the system names none.
fs::path homeDir()
{
	const char* home = std::getenv("HOME");
	if (!home) home = std::getenv("USERPROFILE");
	std::error_code ec;
	return home ? fs::weakly_canonical(fs::path(home), ec) : fs::path();
}

/// An effect names its files from its own folder. Before it is saved to
/// another one, every such name that leads to a file is rewritten to lead
/// there from `toDir`. Names of builtin textures, absolute paths and names
/// that lead nowhere stay as they are.
void rebaseFiles(Effect& effect, const AssetCache& assets, const std::string& toDir)
{
	std::error_code ec;
	const fs::path to = fs::weakly_canonical(fs::path(toDir.empty() ? "." : toDir), ec);
	auto rebased = [&](const std::string& file) {
		if (file.empty() || fs::path(file).is_absolute()) return file;
		// only names found from the effect's folder: one found through a
		// search path (the samples) is found the same way from anywhere
		const std::string at = assets.baseDir().empty() ? file : (fs::path(assets.baseDir()) / file).string();
		if (!fileExists(at)) return file;
		const fs::path there = fs::proximate(fs::weakly_canonical(fs::path(at), ec), to, ec);
		return ec || there.empty() ? file : there.generic_string();
	};
	for (Track& track : effect.tracks) {
		for (const Property& p : trackProperties(track)) {
			if (p.kind != PropKind::Text || !p.isFile || p.readOnly) continue;
			const std::string file = getText(p);
			if (std::find(p.options.begin(), p.options.end(), file) != p.options.end()) continue;
			if (const std::string moved = rebased(file); moved != file) setText(p, moved);
		}
		if (auto* baked = track.as<BakedParticleTrackData>())
			baked->cacheFile = rebased(baked->cacheFile);
	}
}

std::string slug(const std::string& s)
{
	std::string out;
	for (char c : s) {
		// letters outside ASCII stay as they are: a name in Cyrillic is still a name
		if (static_cast<unsigned char>(c) >= 0x80) out += c;
		else if (std::isalnum(static_cast<unsigned char>(c))) out += char(std::tolower(static_cast<unsigned char>(c)));
		else if (!out.empty() && out.back() != '_') out += '_';
	}
	while (!out.empty() && out.back() == '_') out.pop_back();
	return out.empty() ? "effect" : out;
}

Modifiers modsOf(int m)
{
	Modifiers r;
	r.shift = (m & GLFW_MOD_SHIFT) != 0;
	r.ctrl = (m & GLFW_MOD_CONTROL) != 0;
	r.alt = (m & GLFW_MOD_ALT) != 0;
	r.super = (m & GLFW_MOD_SUPER) != 0;
	return r;
}

constexpr float kToolbarHeight = 36.f;	///< a row of the toolbar
constexpr float kInspectorWidth = 360.f;
/// Narrower windows stack the panels: the side inspector would leave the
/// viewport less than its own width.
constexpr float kNarrowWidth = 2.f * kInspectorWidth;
constexpr float kPanelTabsHeight = 30.f;

// A status message shows this long, then fades out over kStatusFade.
constexpr double kStatusShown = 6.0;
constexpr double kStatusFade = 2.0;
// After input the window keeps drawing at full rate this long (hover and
// other follow-ups), then waits for events.
constexpr double kBusyAfterInput = 1.0;
// The longest wait for events while idle: how late a finished shader cook
// or hot reload may show.
constexpr double kIdleWait = 0.25;
/// Requests of local clients answered between two frames, at most.
constexpr int kRequestsPerFrame = 8;

} // namespace

EditorApp::EditorApp() = default;
EditorApp::~EditorApp() { shutdown(); }

// ---------------------------------------------------------------------------
// setup
// ---------------------------------------------------------------------------

bool EditorApp::init(const EditorOptions& o, std::string& error)
{
	m_samplesDir = FXFORGE_SAMPLES_DIR;
#ifndef FXFORGE_NO_VULKAN
	glfwInitVulkanLoader(vkGetInstanceProcAddr);
#endif
	// Headless, GLFW's null platform stands in for the display: its window
	// only carries the size, and frames go to an offscreen image.
	if (o.headless)
		glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_NULL);
	if (!glfwInit()) {
		error = "GLFW could not start";
		return false;
	}
	glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
	// timed runs (screenshots, scripted input) neither take the keyboard focus
	// nor listen to the real mouse and keyboard: keys typed into another app
	// while one starts must not edit the effect
	// A headless run has no mouse or keyboard to listen to.
	m_liveInput = o.frames <= 0 && !o.headless;
	if (!m_liveInput) {
		glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
		glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
	}
#ifdef FXFORGE_NO_VULKAN
	// the canvas at the browser's pixel density
	glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
#endif
	m_window = glfwCreateWindow(o.width, o.height, "FX Forge", nullptr, nullptr);
	if (!m_window) {
		error = "could not open a window";
		return false;
	}
	glfwSetWindowUserPointer(m_window, this);
#ifdef FXFORGE_NO_VULKAN
	// the canvas fills the page and follows its size (see webStep too)
	emscripten_glfw_make_canvas_resizable(m_window, "window", nullptr);
#endif
	// The system's file dialogs only where somebody can answer one. They
	// start before the sound does: see FileDialogs::attach.
	m_dialogsOn = m_liveInput && !o.headless && !o.noDialogs;
	if (m_dialogsOn) m_dialogs.attach(m_window);
	glfwSetCursorPosCallback(m_window, [](GLFWwindow* w, double x, double y) {
		if (appOf(w)->m_liveInput && !appOf(w)->m_inDialog) appOf(w)->onCursor(x, y);
	});
	glfwSetMouseButtonCallback(m_window, [](GLFWwindow* w, int b, int a, int m) {
		// a release still gets through, to end a gesture the dialog cut short
		if (appOf(w)->m_liveInput && !(appOf(w)->m_inDialog && a == GLFW_PRESS)) appOf(w)->onButton(b, a, m);
	});
	glfwSetScrollCallback(m_window, [](GLFWwindow* w, double, double dy) {
		if (appOf(w)->m_liveInput && !appOf(w)->m_inDialog) appOf(w)->onScroll(dy);
	});
	glfwSetKeyCallback(m_window, [](GLFWwindow* w, int k, int, int a, int m) {
		if (appOf(w)->m_liveInput && !(appOf(w)->m_inDialog && a != GLFW_RELEASE)) appOf(w)->onKey(k, a, m);
	});
	glfwSetCharCallback(m_window, [](GLFWwindow* w, unsigned cp) {
		if (appOf(w)->m_liveInput && !appOf(w)->m_inDialog) appOf(w)->onChar(cp);
	});
	// what the system changes about the window: draw it again
	glfwSetWindowRefreshCallback(m_window, [](GLFWwindow* w) { appOf(w)->m_redraw = true; });
	glfwSetFramebufferSizeCallback(m_window, [](GLFWwindow* w, int, int) { appOf(w)->m_redraw = true; });
	glfwSetWindowContentScaleCallback(m_window, [](GLFWwindow* w, float, float) { appOf(w)->m_redraw = true; });
	glfwSetWindowFocusCallback(m_window, [](GLFWwindow* w, int focused) {
		appOf(w)->m_redraw = true;
		if (!focused && appOf(w)->m_liveInput) appOf(w)->onKey(-1, GLFW_RELEASE, 0);
	});

#ifndef FXFORGE_NO_VULKAN
	// vsync off for timed runs so frames are not throttled
	const float scale = std::clamp(o.scale, 0.25f, 4.f);
	if (o.headless) {
		if (!m_ctx.initOffscreen(uint32_t(std::lround(float(o.width) * scale)), uint32_t(std::lround(float(o.height) * scale)),
				o.validation, error))
			return false;
	} else if (!m_ctx.init(m_window, o.frames == 0, o.validation, error)) {
		return false;
	}
	m_renderer = createViewportRenderer(o.renderer, error);
	if (!m_renderer)
		return false;
	if (!m_renderer->init(m_ctx, error)) {
		if (std::string(m_renderer->name()) == "classic")
			return false;
		// The default backend failed (a missing feature, say): the classic one
		// needs nothing more than the window does.
		std::cerr << "fxforge: " << m_renderer->name() << " renderer unavailable (" << error << "), using classic\n";
		m_renderer->shutdown();
		error.clear();
		m_renderer = createViewportRenderer("classic", error);
		if (!m_renderer || !m_renderer->init(m_ctx, error))
			return false;
	}
	if (m_renderer->solvesParticles())
		m_player.setSolve(EffectPlayer::Solve::Renderer);

	glfwGetWindowSize(m_window, &m_width, &m_height);
	int fbw = 0, fbh = 0;
	glfwGetFramebufferSize(m_window, &fbw, &fbh);
	m_pixelScale = m_width > 0 ? float(fbw) / float(m_width) : 1.f;
	if (o.headless)
		m_pixelScale = m_width > 0 ? float(m_ctx.extent().width) / float(m_width) : 1.f;

	if (!m_gui.init(m_ctx, { FXFORGE_DATA_DIR, GAMEGUI_DATA_DIR }, m_width, m_height, m_pixelScale, error))
		return false;
#else
	m_web = web::createBackend(error);
	if (!m_web)
		return false;
	m_ground = web::groundModel();
	web::addGrid(m_grid);
	glfwGetWindowSize(m_window, &m_width, &m_height);
	int fbw = 0, fbh = 0;
	glfwGetFramebufferSize(m_window, &fbw, &fbh);
	m_pixelScale = m_width > 0 ? float(fbw) / float(m_width) : 1.f;
	const auto makeDevice = [this](std::shared_ptr<gui::filesystem> fs) { return m_web->createGuiDevice(std::move(fs)); };
	if (!m_gui.init(makeDevice, { FXFORGE_DATA_DIR, GAMEGUI_DATA_DIR }, m_width, m_height, m_pixelScale, error))
		return false;
#endif
	m_gui.showCursor(!m_liveInput);	// the system's cursor is enough where there is one
	m_gui.setCommandHandler([this](const std::string& name, const std::vector<std::string>& args) { command(name, args); });
	m_gui.setDrawHandler([this](const std::string& panel, const Box& area) { draw(panel, area); });
	if (!m_gui.loadLayout("editor/layout.xml")) {
		error = "editor/layout.xml did not load";
		return false;
	}
	// the 3D goes under the GUI: recorded before it, in the Viewport panel's
	// area (the panel draws nothing itself)
	if (!m_gui.find("Viewport")) {
		error = "the layout has no Viewport window";
		return false;
	}
	layout();

	// A video's sound is mixed offline, in step with its frames.
	const std::string videoKind = VideoWriter::kindOf(o.record);
	if (!o.mute && (videoKind == "mov" || videoKind == "ffmpeg"))
		m_audio.initOffline(48000);
	else
		m_audio.init(o.mute || o.headless || !o.screenshot.empty() || !o.record.empty());
	m_assets.addSearchPath(m_samplesDir);
#ifdef FXFORGE_NO_VULKAN
	// a sample saved from the page and dropped back on it is in /uploads, with
	// its files still named from the samples' folder ("../models/x.glb")
	m_assets.addSearchPath(m_samplesDir + "/effects");
	web::followVisibility(m_audio);
#endif
	m_player.bind(&m_doc.effect, &m_assets, &m_audio);
	m_player.setEventHandler([this](const FiredEvent& e) {
		m_viewport.eventFired(e, glfwGetTime());
		std::printf("event %-12s t=%.3f %s\n", e.name.c_str(), double(e.time), e.payload.c_str());
	});
	startShaderReload(o);
	return true;
}

// ---------------------------------------------------------------------------
// shader hot reload
// ---------------------------------------------------------------------------

#if FXFORGE_HOT_RELOAD
namespace {
std::vector<std::string> formatted(const std::vector<sfx::Diagnostic>& diagnostics)
{
	std::vector<std::string> out;
	for (sfx::Diagnostic d : diagnostics) {
		// the file name alone: the viewport's line is short, and Slang's own
		// message repeats the full path for a terminal
		d.file = fs::path(d.file).filename().string();
		out.push_back(sfx::format(d));
	}
	if (out.empty())
		out.push_back("the cook failed without a message");
	return out;
}
} // namespace
#endif

void EditorApp::startShaderReload(const EditorOptions& o)
{
#if FXFORGE_HOT_RELOAD
	// Timed runs (tests, captures) draw with the shaders built in, unless
	// told where to reload them from.
	if (o.shaderDir.empty() && (o.frames > 0 || o.headless))
		return;
	const fs::path dir = o.shaderDir.empty() ? fs::path(FXFORGE_SHADER_DIR) : fs::path(o.shaderDir);
	std::error_code ec;
	if (!fs::is_regular_file(dir / "fx.slang", ec)) {
		if (!o.shaderDir.empty())
			status("No fx.slang in " + dir.string() + ": shader reload is off", true);
		return;
	}
	// As CMakeLists.txt has sfxc cook it.
	sfx::CookOptions co;
	co.path = (dir / "fx.slang").string();
	co.includeDirs.push_back(dir.string());
	co.targets = sfx::targetBit(sfx::Target::SpirV);
	co.optimization = 2;
	co.columnMajor = true;
	if (!m_ctx.multiviewEnabled())
		co.defines.emplace_back("FX_NO_MULTIVIEW", "1");
	auto make = [co] { return std::make_unique<sfx::Reloader>(co); };
	if (o.frames > 0 || o.headless) {
		// a timed run: the first cook now, so every frame sees the same shaders
		adoptShaders(make);
	} else {
		m_shaderStart = std::async(std::launch::async, make);
	}
#else
	if (!o.shaderDir.empty())
		std::cerr << "fxforge: --shader-dir needs a build with FXFORGE_HOT_RELOAD\n";
#endif
}

void EditorApp::pollShaders()
{
#if FXFORGE_HOT_RELOAD
	if (m_shaderStart.valid() && m_shaderStart.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		adoptShaders([this] { return m_shaderStart.get(); });
	// Scripts take changes only in `reload` steps: a cook this took between a
	// script's `copy` and its `reload` would leave the step waiting. So do
	// timed runs, which are scripts too.
	if (!m_shaders || !m_liveInput || m_scriptRunning)
		return;
	if (std::optional<sfx::Reloader::Change> c = m_shaders->poll())
		applyShaders(c->ok, formatted(c->errors), true);
#endif
}

void EditorApp::adoptShaders(const std::function<std::unique_ptr<sfx::Reloader>()>& make)
{
#if FXFORGE_HOT_RELOAD
	try {
		m_shaders = make();
	} catch (const std::exception& e) {
		m_shaders.reset();
		status(std::string("Shader reload is off: ") + e.what(), true);
		return;
	}
	applyShaders(m_shaders->package() != nullptr, formatted(m_shaders->errors()), false);
#else
	(void)make;
#endif
}

void EditorApp::applyShaders(bool ok, const std::vector<std::string>& errors, bool announce)
{
#if FXFORGE_HOT_RELOAD
	m_redraw = true;
	if (!ok) {
		m_shaderErrors = errors;
		for (const std::string& e : errors)
			std::cerr << e << "\n";
		status("fx.slang did not compile; drawing with the shaders before it", true);
		return;
	}
	std::string error;
	if (!m_renderer->reloadShaders(*m_shaders->package(), error)) {
		m_shaderErrors = { error };
		status("Shader reload: " + error, true);
		return;
	}
	m_shaderErrors.clear();
	if (announce)
		status("Shaders reloaded");
#else
	(void)ok;
	(void)errors;
	(void)announce;
#endif
}

void EditorApp::shutdown()
{
	if (!m_window)
		return;
	m_live.close();
#ifndef FXFORGE_NO_VULKAN
	m_ctx.waitIdle();
#endif
	m_player.bind(nullptr, nullptr, nullptr);
	m_gui.shutdown();
	// The first cook cannot be cut short: quitting while it runs waits for it
	// (a second or two). A detached cook could outlive Slang's globals at exit.
	if (m_shaderStart.valid())
		m_shaderStart.wait();
	m_shaderStart = {};
	m_shaders.reset();
#ifndef FXFORGE_NO_VULKAN
	if (m_renderer) m_renderer->shutdown();
	m_renderer.reset();
	m_ctx.shutdown();
#else
	m_web.reset();
#endif
	glfwDestroyWindow(m_window);
	glfwTerminate();
	m_window = nullptr;
}

void EditorApp::layout()
{
	const float W = float(m_width), H = float(m_height);
	m_narrow = W < kNarrowWidth;
	m_toolbar.setCompact(m_narrow);
	const float top = kToolbarHeight * float(m_toolbar.rows(W));
	m_gui.setArea("ToolbarBg", { 0.f, 0.f, W, top });
	m_gui.setVisible("PanelTabs", m_narrow);
	if (m_narrow) {
		// top to bottom: viewport, timeline, the tabs, then Inspector or
		// Curves in the rest
		const float rest = std::max(H - top, 0.f);
		const float viewY1 = top + std::round(rest * 0.36f);
		const float timelineY1 = viewY1 + std::round(std::clamp(rest * 0.24f, 96.f, 220.f));
		const float tabsY1 = timelineY1 + kPanelTabsHeight;
		m_gui.setArea("Viewport", { 0.f, top, W, viewY1 });
		m_gui.setArea("ViewportOverlay", { 0.f, top, W, viewY1 });
		m_gui.setArea("Timeline", { 0.f, viewY1, W, timelineY1 });
		m_gui.setArea("PanelTabs", { 0.f, timelineY1, W, tabsY1 });
		m_gui.setArea("Inspector", { 0.f, tabsY1, W, std::max(H, tabsY1) });
		m_gui.setArea("Curves", { 0.f, tabsY1, W, std::max(H, tabsY1) });
		m_gui.setVisible("Inspector", !m_curvesTab);
		m_gui.setVisible("Curves", m_curvesTab);
		return;
	}
	m_gui.setVisible("Inspector", true);
	m_gui.setVisible("Curves", true);
	const float bottom = std::min(380.f, H * 0.45f);
	const float timelineH = bottom * 0.55f;
	const float left = W - kInspectorWidth;
	m_gui.setArea("Inspector", { left, top, W, H });
	m_gui.setArea("Viewport", { 0.f, top, left, H - bottom });
	m_gui.setArea("ViewportOverlay", { 0.f, top, left, H - bottom });
	m_gui.setArea("Timeline", { 0.f, H - bottom, left, H - bottom + timelineH });
	m_gui.setArea("Curves", { 0.f, H - bottom + timelineH, left, H });
}

void EditorApp::showCurvesTab(bool curves)
{
	if (curves == m_curvesTab)
		return;
	if (curves)
		m_inspector.commitEdit();
	m_curvesTab = curves;
	layout();
	m_redraw = true;
}

// ---------------------------------------------------------------------------
// main loop
// ---------------------------------------------------------------------------

int EditorApp::run(const EditorOptions& o)
{
	std::string error;
	if (!init(o, error)) {
		std::cerr << "fxforge: " << error << "\n";
		return 1;
	}

	if (!o.effect.empty()) {
		openEffect(o.effect);
	} else {
		command("new");
	}
	if (o.select >= 0 && o.select < int(m_doc.effect.tracks.size()))
		m_doc.select(m_doc.effect.tracks[size_t(o.select)].id);
	if (!o.curve.empty()) {
		m_doc.refresh();
		m_doc.sel.prop = o.curve;
	}
	for (const std::string& c : o.commands) {
		// "NAME ARGUMENT": what follows the name is one argument, spaces and all
		const size_t space = c.find(' ');
		if (space == std::string::npos) command(c);
		else command(c.substr(0, space), { c.substr(space + 1) });
	}
	if (o.time >= 0.f)
		m_player.seek(o.time);
	if (o.play)
		m_player.play();
	if (o.frames > 0) {
		// a stable view for scripted runs
		m_list.clear();
		m_player.collect(m_list);
		frameView();
		m_player.seek(m_player.time());
	}
	if (o.camera) {
		m_viewport.camera.target = o.cameraTarget;
		m_viewport.camera.distance = o.cameraDistance;
		m_viewport.camera.yaw = o.cameraYaw;
		m_viewport.camera.pitch = o.cameraPitch;
	}
	// last, so a client never sees a document still being set up
	if (o.listen.value_or(o.frames <= 0 && !o.headless) && !openLive()
		&& o.headless && o.listen && o.frames <= 0)
		return 1;	// it would stay up with nothing able to reach it

#ifdef FXFORGE_NO_VULKAN
	// The browser owns the loop: one step per animation frame, and run()
	// returns at once with the editor still running (see webStep).
	m_webLast = m_webFpsTime = m_lastInput = glfwGetTime();
	emscripten_set_main_loop_arg([](void* app) { static_cast<EditorApp*>(app)->webStep(); }, this, 0, false);
	return 0;
#else
	double last = glfwGetTime();
	double fpsTime = last;
	int fpsFrames = 0;
	int frameNo = 0;
	int exitCode = 0;
	// a click spans frames (move, press, release) like real input, so gamegui
	// sees the hover before the press
	// gamegui hit-tests correctly only after its first updates
	std::vector<std::string> input;
	if (!o.input.empty())
		input.push_back("wait 3");
	for (const std::string& step : o.input) {
		std::istringstream in(step);
		std::string op, x, y, rest;
		in >> op;
		if ((op == "click" || op == "dbl") && (in >> x >> y)) {
			std::string b = "0";
			in >> b;
			std::getline(in, rest);
			input.push_back("move " + x + " " + y);
			for (int i = 0; i < (op == "dbl" ? 2 : 1); ++i) {
				input.push_back("down " + b + rest);
				input.push_back("up " + b + rest);
			}
		} else {
			input.push_back(step);
		}
	}
	size_t inputPos = 0;
	int inputWait = 0;

	// a video of the run: every frame, at its own fixed rate
	VideoWriter video;
	VideoOptions videoOptions;
	videoOptions.fps = std::clamp(o.fps, 1, 240);
	videoOptions.audioRate = m_audio.offline() ? m_audio.sampleRate() : 0;
	const bool recording = !o.record.empty();
	const float fixedDt = recording ? 1.f / float(videoOptions.fps) : 1.f / 60.f;
	std::vector<uint8_t> videoFrame;
	std::vector<float> mix;
	uint64_t mixed = 0;

	m_lastInput = last;
	bool wasIdle = false;
	while (!glfwWindowShouldClose(m_window)) {
		// With nothing moving, wait for input instead of drawing the same
		// frame at the display's rate; the timeout keeps background work
		// (shader cooks, hot reload) coming in.
		const bool idle = o.frames <= 0 && !recording && input.empty() && !m_dialog && !busy(glfwGetTime());
		if (idle) {
			if (!wasIdle) m_redraw = true;	// the last frame of a fade, say
			m_audio.suspendWhenSilent();
			const double wait = idleTimeout(glfwGetTime());
			// a client's request ends the wait (openLive), so one that is
			// already in is not waited for
			if (!m_live.wait(std::chrono::milliseconds(0))) {
				glfwWaitEventsTimeout(wait);
				// the null platform's wait returns at once: wait it out, or a
				// headless run that stays up takes a whole core
				if (o.headless) m_live.wait(std::chrono::ceil<std::chrono::milliseconds>(std::chrono::duration<double>(wait)));
			}
			// the wait is not effect time: the frame after it steps like any
			// other (Space after a pause starts at the playhead)
			last = glfwGetTime() - fixedDt;
			pollShaders();	// a finished cook or an edited shader file
		} else {
			glfwPollEvents();
			// no display paces a headless run's frames
			if (o.headless && o.frames <= 0) std::this_thread::sleep_for(std::chrono::duration<double>(1.0 / 60.0));
		}
		wasIdle = idle;
		// A dialog blocks until it is closed. It opens here, outside the
		// input callback that asked for it, so that callback has returned
		// before the window loses the keyboard to the dialog.
		if (m_dialog) {
			const std::function<void()> dialog = std::move(m_dialog);
			m_dialog = nullptr;
			// The system runs its own event loop while the dialog is up, and
			// input still queued for this window arrives inside it: the
			// second click of a double click on Open would ask for the
			// dialog again. Presses wait until the dialog is gone.
			m_inDialog = true;
			dialog();
			m_inDialog = false;
			m_dialog = nullptr;
			last = glfwGetTime();	// the wait is not effect time
			// What it chose (a Browse... path) edits the effect with no input
			// of its own: count it, so the edit is committed this frame.
			noteInput(true);
		}
		serveLive();
		// A wake that brought no input and no news leaves the window as it
		// is: no frame.
		if (idle && !m_redraw)
			continue;
		m_redraw = false;
		const double now = glfwGetTime();
		float dt = float(now - last);
		last = now;
		// a timed run steps by its own clock, however long a frame is (a
		// 5 fps video steps 0.2 s); only real time is kept from jumping
		if (o.frames > 0) dt = fixedDt;
		else dt = std::min(dt, 0.1f);
		// Idle frames come every kIdleWait and say nothing of the effect's
		// cost: the readout keeps the last full-rate figure.
		if (idle) {
			fpsFrames = 0;
			fpsTime = now;
		}
		++fpsFrames;
		if (now - fpsTime >= 0.5) {
			m_fps = float(fpsFrames / (now - fpsTime));
			fpsFrames = 0;
			fpsTime = now;
		}

		// scripted input: steps run on consecutive frames; "wait N" skips frames
		std::string stepShot;
		if (inputWait > 0) {
			--inputWait;
		} else if (inputPos < input.size()) {
			if (!inputStep(input[inputPos], inputWait, stepShot)) {
				std::cerr << "fxforge: bad input step: " << input[inputPos] << "\n";
				exitCode = 2;
				break;
			}
			++inputPos;
		}
		const bool inputDone = inputPos >= input.size() && inputWait == 0;
		m_scriptRunning = !inputDone;

		const bool last_ = o.frames > 0 && frameNo + 1 >= o.frames && inputDone;
		frame(dt, (last_ && !o.screenshot.empty()) || !stepShot.empty() || recording);
		++frameNo;
		if (recording) {
			uint32_t w = 0, h = 0;
			std::string videoError;
			bool ok = m_ctx.readPixels(videoFrame, w, h);
			if (ok && !video.isOpen())
				ok = video.open(o.record, w, h, videoOptions, videoError);
			ok = ok && video.addFrame(videoFrame);
			if (!ok) {
				std::cerr << "fxforge: could not record " << o.record << (videoError.empty() ? "" : ": " + videoError) << "\n";
				video.cancel();	// no half a video left looking like a whole one
				exitCode = 1;
				break;
			}
			if (video.takesAudio()) {
				const uint64_t upTo = uint64_t(frameNo) * videoOptions.audioRate / uint64_t(videoOptions.fps);
				const size_t want = size_t(upTo - mixed);
				mix.assign(want * 2, 0.f);
				m_audio.render(mix.data(), want);
				video.addAudio(mix.data(), want);
				mixed = upTo;
			}
		}
		if (!stepShot.empty()) {
			std::vector<uint8_t> rgba;
			uint32_t w = 0, h = 0;
			if (m_ctx.readPixels(rgba, w, h) && writePng(stepShot, rgba, w, h))
				std::printf("screenshot %s (%ux%u)\n", stepShot.c_str(), w, h);
		}
		if (last_) {
			if (!o.screenshot.empty()) {
				std::vector<uint8_t> rgba;
				uint32_t w = 0, h = 0;
				if (m_ctx.readPixels(rgba, w, h) && writePng(o.screenshot, rgba, w, h)) {
					std::printf("screenshot %s (%ux%u)\n", o.screenshot.c_str(), w, h);
				} else {
					std::cerr << "fxforge: could not write " << o.screenshot << "\n";
					exitCode = 1;
				}
			}
			break;
		}
	}
	if (video.isOpen()) {
		const size_t count = video.frames();
		std::string videoError;
		if (video.close(videoError)) {
			std::printf("video %s (%zu frames at %d fps)\n", o.record.c_str(), count, videoOptions.fps);
		} else {
			std::cerr << "fxforge: could not record " << o.record << ": " << videoError << "\n";
			exitCode = 1;
		}
	}
	shutdown();
	return exitCode;
#endif
}

#ifdef FXFORGE_NO_VULKAN
void EditorApp::webStep()
{
	// The window follows the page's size. emscripten_glfw_make_canvas_resizable
	// does this too, but only from a ResizeObserver, which a page in a hidden
	// tab may not run.
	const int pageW = EM_ASM_INT({ return window.innerWidth; }), pageH = EM_ASM_INT({ return window.innerHeight; });
	int winW = 0, winH = 0;
	glfwGetWindowSize(m_window, &winW, &winH);
	if (pageW > 0 && pageH > 0 && (pageW != winW || pageH != winH)) {
		glfwSetWindowSize(m_window, pageW, pageH);
		m_redraw = true;
	}

	// With nothing moving, no frame: the canvas keeps showing the last one.
	const double now = glfwGetTime();
	const bool idle = !busy(now);
	if (idle) {
		if (!m_webWasIdle) m_redraw = true;	// the last frame of a fade, say
		m_audio.suspendWhenSilent();
	}
	m_webWasIdle = idle;
	if (idle && !m_redraw) {
		m_webLast = now;	// the wait is not effect time
		return;
	}
	m_redraw = false;
	const float dt = std::min(float(now - m_webLast), 0.1f);
	m_webLast = now;
	if (idle) {
		m_webFpsFrames = 0;
		m_webFpsTime = now;
	}
	++m_webFpsFrames;
	if (now - m_webFpsTime >= 0.5) {
		m_fps = float(m_webFpsFrames / (now - m_webFpsTime));
		m_webFpsFrames = 0;
		m_webFpsTime = now;
	}
	if (!frame(dt, false)) m_redraw = true;	// the canvas was not ready for it: try again
}
#endif

bool EditorApp::frame(float dt, bool capture, bool bare)
{
	// window size changes
	int w = 0, h = 0;
	glfwGetWindowSize(m_window, &w, &h);
	if ((w != m_width || h != m_height) && w > 0 && h > 0) {
		m_width = w;
		m_height = h;
		m_gui.resize(w, h);
		layout();
	}
	// and its density: another display, or the browser's zoom
	int fbw = 0, fbh = 0;
	glfwGetFramebufferSize(m_window, &fbw, &fbh);
#ifndef FXFORGE_NO_VULKAN
	if (m_ctx.offscreen()) fbw = int(m_ctx.extent().width);	// --scale, whatever the display
#endif
	if (fbw > 0 && m_width > 0) {
		m_pixelScale = float(fbw) / float(m_width);
		if (!m_gui.setPixelScale(m_pixelScale)) m_redraw = true;	// an idle editor would stop short of it
	}

	m_player.advance(dt);
	m_doc.refresh();
	m_list.clear();
	m_player.collect(m_list);
	m_preload.clear();
	m_player.preloadMeshes(m_preload);

	m_viewport.setNow(glfwGetTime());
	m_viewport.stats.fps = m_fps;
	m_viewport.stats.particles = m_player.particleCount();
#ifndef FXFORGE_NO_VULKAN
	m_viewport.stats.drawCalls = m_renderer->drawCalls();
#else
	m_viewport.stats.drawCalls = m_web->drawCalls();
#endif
	m_viewport.stats.problems.clear();
	// a broken shader edit: each error's first line, under the effect's own problems
	for (size_t i = 0; i < m_shaderErrors.size() && i < 4; ++i)
		m_viewport.stats.problems.push_back(m_shaderErrors[i].substr(0, m_shaderErrors[i].find('\n')));
	for (const auto& [id, msg] : m_player.problems()) {
		const Track* t = m_doc.effect.find(id);
		m_viewport.stats.problems.push_back((t ? t->name : std::string("track")) + ": " + msg);
	}
	updateTitle();

#ifdef FXFORGE_NO_VULKAN
	(void)capture;
	if (!m_web->beginFrame(uint32_t(std::max(fbw, 0)), uint32_t(std::max(fbh, 0)), glm::vec3(theme::bg)))
		return false;
	{
		const Box vp = m_gui.area("Viewport");
		m_viewport.update(dt);
		m_gizmoLines = bare ? std::vector<LineVertex>() : m_viewport.gizmos();
		// the native viewport's ground and grid (vsd-render's), under the gizmos
		m_sceneLines.clear();
		const bool ground = m_viewport.showGrid;
		if (ground) {
			web::addGround(m_list, m_ground);
			m_sceneLines = m_grid;
		}
		m_sceneLines.insert(m_sceneLines.end(), m_gizmoLines.begin(), m_gizmoLines.end());
		web::SceneFrame sf;
		sf.list = &m_list;
		sf.assets = &m_assets;
		sf.camera = &m_viewport.camera;
		sf.lines = &m_sceneLines;
		sf.ground = ground ? m_ground.get() : nullptr;
		sf.background = m_doc.effect.previewBackground;
		sf.glow = m_doc.effect.glow;
		sf.width = m_web->width();
		sf.height = m_web->height();
		sf.rect = viewportPixels(vp.x0, vp.y0, vp.x1, vp.y1);
		if (!sf.hasRect()) sf.rect = glm::ivec4(0, 0, 1, 1);	// no room: one pixel, not the whole frame
		m_web->prepareScene(sf);
		// the list is the effect's again: framing and picking read it
		if (ground) m_list.meshes.erase(m_list.meshes.begin());
		m_gui.update(dt);
		m_web->drawScene();
		if (!bare) m_gui.render();
		m_web->endFrame();
	}
#else
	if (!m_ctx.beginFrame(bare))
		return false;
	m_gui.beginFrame(m_ctx.cmd(), m_ctx.frameIndex(), m_ctx.extent());
	const Box vp = m_gui.area("Viewport");
	m_viewport.update(dt);
	m_gizmoLines = bare ? std::vector<LineVertex>() : m_viewport.gizmos();
	ViewportFrame vf;
	vf.list = &m_list;
	vf.assets = &m_assets;
	vf.camera = &m_viewport.camera;
	vf.lines = &m_gizmoLines;
	vf.preload = &m_preload;
	vf.grid = m_viewport.showGrid;
	vf.background = m_doc.effect.previewBackground;
	vf.glow = m_doc.effect.glow;
	vf.rect = viewportPixels(vp.x0, vp.y0, vp.x1, vp.y1);
	pollShaders();	// before anything is recorded: a reload waits for the GPU
	m_renderer->prepare(vf);	// may render offscreen: before the window's pass
	m_ctx.beginPass(glm::vec4(theme::bg.r, theme::bg.g, theme::bg.b, 1.f));
	m_gui.update(dt);
	m_renderer->record(m_ctx.cmd());
	if (!bare) m_gui.render();
	m_gui.endFrame();
	m_ctx.endFrame(capture);
#endif

	// One undo step per finished gesture. Edits come only from input (the
	// handlers and the dialogs it opens count it in noteInput), so the effect
	// is compared with its last snapshot (a whole save to JSON) only after
	// some.
	if (!m_capture && !m_inspector.wantsKeyboard() && m_inputEvents != m_committedInput) {
		m_doc.commit();
		m_committedInput = m_inputEvents;
	}
	return true;
}

double EditorApp::idleTimeout(double now) const
{
	// wake in time for a status message's fade, which busy() then draws
	const double toFade = kStatusShown - (now - m_statusTime);
	return !m_status.empty() && toFade > 0.0 ? std::min(kIdleWait, toFade) : kIdleWait;
}

void EditorApp::noteInput(bool mayEdit)
{
	m_redraw = true;
	m_lastInput = glfwGetTime();
	if (mayEdit)
		++m_inputEvents;
}

bool EditorApp::busy(double now) const
{
	if (m_player.playing() || m_capture || m_viewport.animating() || m_gui.animating()
		|| now - m_lastInput < kBusyAfterInput)
		return true;
	const double age = now - m_statusTime;
	return !m_status.empty() && age >= kStatusShown && age <= kStatusShown + kStatusFade;
}

#ifdef FXFORGE_NO_VULKAN
glm::ivec4 EditorApp::viewportPixels(float left, float top, float right, float bottom) const
{
	const int fw = int(m_web->width()), fh = int(m_web->height());
	const float s = m_pixelScale;
	const int x0 = std::clamp(int(std::lround(left * s)), 0, fw);
	const int y0 = std::clamp(int(std::lround(top * s)), 0, fh);
	const int x1 = std::clamp(int(std::lround(right * s)), 0, fw);
	const int y1 = std::clamp(int(std::lround(bottom * s)), 0, fh);
	if (x1 <= x0 || y1 <= y0)
		return glm::ivec4(x0, y0, 0, 0);
	return glm::ivec4(x0, y0, x1 - x0, y1 - y0);
}
#else
VkRect2D EditorApp::viewportPixels(float left, float top, float right, float bottom) const
{
	const VkExtent2D ext = m_ctx.extent();
	const float s = m_pixelScale;
	const int x0 = std::clamp(int(std::lround(left * s)), 0, int(ext.width));
	const int y0 = std::clamp(int(std::lround(top * s)), 0, int(ext.height));
	const int x1 = std::clamp(int(std::lround(right * s)), 0, int(ext.width));
	const int y1 = std::clamp(int(std::lround(bottom * s)), 0, int(ext.height));
	if (x1 <= x0 || y1 <= y0)
		return VkRect2D{ { x0, y0 }, { 0, 0 } };
	return VkRect2D{ { x0, y0 }, { uint32_t(x1 - x0), uint32_t(y1 - y0) } };
}
#endif

void EditorApp::draw(const std::string& panel, const Box& area)
{
	Painter p = m_gui.painter(area);
	if (panel == "ToolbarBg") drawToolbar(p, area);
	else if (panel == "Timeline") m_timeline.draw(p, area);
	else if (panel == "Curves") m_curves.draw(p, area);
	else if (panel == "Inspector") m_inspector.draw(p, area);
	else if (panel == "ViewportOverlay") m_viewport.draw(p, area);
	else if (panel == "PanelTabs") drawPanelTabs(p, area);
}

void EditorApp::drawPanelTabs(Painter& p, const Box& area)
{
	p.rect(area, theme::header);
	p.line({ area.x0, area.y1 - 0.5f }, { area.x1, area.y1 - 0.5f }, theme::border);
	const char* names[] = { "Inspector", "Curves" };
	const float w = (area.x1 - area.x0) * 0.5f;
	for (int i = 0; i < 2; ++i) {
		const Box b{ area.x0 + w * float(i), area.y0, area.x0 + w * float(i + 1), area.y1 };
		const bool on = (i == 1) == m_curvesTab;
		if (on)
			p.rect({ b.x0 + 12.f, b.y1 - 3.f, b.x1 - 12.f, b.y1 - 1.f }, theme::accent);
		p.text(b, names[i], on ? theme::text : theme::dim, Align::Center);
	}
	p.line({ area.x0 + w, area.y0 + 7.f }, { area.x0 + w, area.y1 - 7.f }, theme::border);
}

void EditorApp::drawToolbar(Painter& p, const Box& area)
{
	p.rect(area, theme::header);
	p.line({ area.x0, area.y1 - 0.5f }, { area.x1, area.y1 - 0.5f }, theme::border);
	m_toolbar.draw(p, area);
	// A message takes the name's place while it shows: the buttons leave it
	// too little room beside the name.
	// right of the buttons (of their last row, when they wrap)
	const Box spare = m_toolbar.spare();
	float a = 0.f;
	if (!m_status.empty()) {
		const double age = glfwGetTime() - m_statusTime;
		a = float(std::clamp(1.0 - (age - kStatusShown) / kStatusFade, 0.0, 1.0));
	}
	if (a > 0.f) {
		const glm::vec4 c = m_statusError ? glm::vec4(1.f, 0.5f, 0.45f, a) : theme::withAlpha(theme::text, a);
		p.text({ spare.x0 + 16.f, spare.y0, spare.x1 - 12.f, spare.y1 }, m_status, c, Align::Left, true);
	} else if (const char* name = "FX FORGE"; spare.x0 + 16.f + p.textWidth(name) <= spare.x1 - 12.f) {
		// the name only where the buttons leave room for it
		const Box brand{ std::max(spare.x0 + 16.f, area.x1 - kInspectorWidth), spare.y0, spare.x1 - 12.f, spare.y1 };
		p.text(brand, name, theme::accent, Align::Right);
	}
}

void EditorApp::updateTitle()
{
	std::string t = "FX Forge - " + m_doc.effect.name;
	if (!m_doc.path.empty()) t += "  (" + fs::path(m_doc.path).filename().string() + ")";
	if (m_doc.dirty()) t += " *";
	// tells two windows on copies of one effect apart
	if (!m_session.empty()) t += " [" + m_session + "]";
	if (t != m_title) {
		m_title = t;
		glfwSetWindowTitle(m_window, t.c_str());
	}
}

// ---------------------------------------------------------------------------
// services
// ---------------------------------------------------------------------------

void EditorApp::seek(float t)
{
	m_player.pause();
	m_player.seek(t);
}

void EditorApp::showMenu(const std::string& id, const std::vector<std::string>& items)
{
	++m_menuShown;
	m_gui.showMenu(id, items);
}

void EditorApp::showDropdown(const std::string& id, const std::vector<std::string>& items, const Box& anchor)
{
	++m_menuShown;
	m_gui.showMenu(id, items, &anchor);
}

void EditorApp::status(const std::string& message, bool error)
{
	m_status = message;
	m_statusError = error;
	m_statusTime = glfwGetTime();
	m_redraw = true;
	// flushed: scripts follow the editor's log while it runs
	(error ? std::cerr : std::cout) << (error ? "error: " : "") << message << std::endl;
}

std::vector<std::string> EditorApp::listFiles(const std::vector<std::string>& extensions)
{
	const fs::path base = m_assets.baseDir().empty() ? fs::current_path() : fs::path(m_assets.baseDir());
	std::vector<fs::path> roots = { base, base / "..", base / "../models", base / "../sounds", base / "../textures",
		fs::path(m_samplesDir) / "models", fs::path(m_samplesDir) / "sounds" };
	std::set<std::string> seen;
	std::vector<std::string> out;
	std::error_code ec;
	for (const fs::path& root : roots) {
		if (!fs::is_directory(root, ec))
			continue;
		for (const auto& entry : fs::directory_iterator(root, ec)) {
			if (!entry.is_regular_file(ec))
				continue;
			std::string ext = entry.path().extension().string();
			std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
			if (std::find(extensions.begin(), extensions.end(), ext) == extensions.end())
				continue;
			const fs::path canon = fs::weakly_canonical(entry.path(), ec);
			if (!seen.insert(canon.string()).second)
				continue;
			out.push_back(fs::proximate(canon, fs::weakly_canonical(base, ec), ec).generic_string());
		}
	}
	std::sort(out.begin(), out.end());
	return out;
}

// ---------------------------------------------------------------------------
// local clients
// ---------------------------------------------------------------------------

bool EditorApp::openLive()
{
	m_session = live::newSessionId();
	std::string why;
	if (!m_live.open(live::runtimeDir(), m_session, why, [] { glfwPostEmptyEvent(); })) {
		m_session.clear();
		status("The editor is not listening: " + why, true);
		return false;
	}
	return true;
}

void EditorApp::serveLive()
{
	// a few a frame: a client that asks without pause must not stop the window
	for (int i = 0; i < kRequestsPerFrame; ++i) {
		std::optional<live::Request> request = m_live.poll();
		if (!request)
			return;
		const uint64_t before = m_doc.revision();
		const nlohmann::json reply = handleLive(*this, m_session, request->body());
		request->reply(reply);
		// Draw what it did. A client that only looks leaves an idle window
		// asleep: a capture is drawn aside.
		const nlohmann::json method = request->body().value("method", nlohmann::json());
		if (method != "hello" && method != "state" && method != "capture")
			noteInput(false);
		// "do it again to discard" was about the document as it was
		if (m_doc.revision() != before)
			m_pendingDiscard.clear();
		if (reply.value("ok", false) && method == "apply")
			status("MCP: " + request->body()["params"]["undoLabel"].get<std::string>());
	}
}

bool EditorApp::focused() const
{
	return !m_liveInput || glfwGetWindowAttrib(m_window, GLFW_FOCUSED) != 0;
}

bool EditorApp::soloed(uint32_t id) const
{
	const std::vector<uint32_t>& solo = m_player.viewSolo();
	return std::find(solo.begin(), solo.end(), id) != solo.end();
}

void EditorApp::setPlaying(bool on)
{
	if (!on) {
		m_player.pause();
		return;
	}
	if (!m_doc.effect.loop && m_player.time() >= m_doc.effect.duration - 1e-4f) m_player.seek(0.f);
	m_player.play();
}

bool EditorApp::snapshot(std::string& image, uint32_t& width, uint32_t& height, std::string& error)
{
#ifdef FXFORGE_NO_VULKAN
	(void)image;
	(void)width;
	(void)height;
	error = "the browser build takes no pictures";
	return false;
#else
	// a frame of its own, with no time passing, drawn aside: the window keeps
	// showing what it did
	std::vector<uint8_t> window;
	uint32_t windowW = 0, windowH = 0;
	if (!frame(0.f, true, true) || !m_ctx.readPixels(window, windowW, windowH)) {
		error = "nothing can be drawn: is the window minimized?";
		return false;
	}
	const Box area = m_gui.area("Viewport");
	const VkRect2D view = viewportPixels(area.x0, area.y0, area.x1, area.y1);
	width = view.extent.width;
	height = view.extent.height;
	if (width == 0 || height == 0 || view.offset.x + width > windowW || view.offset.y + height > windowH) {
		error = "the window has no room for the view";
		return false;
	}
	std::vector<uint8_t> pixels(size_t(width) * height * 4);
	for (uint32_t row = 0; row < height; ++row) {
		const size_t from = (size_t(view.offset.y + row) * windowW + size_t(view.offset.x)) * 4;
		std::copy_n(window.begin() + std::ptrdiff_t(from), size_t(width) * 4, pixels.begin() + std::ptrdiff_t(size_t(row) * width * 4));
	}
	// beside the socket, in the folder only this user can open
	const std::string file = m_live.picturePath();
	if (!writePng(file, pixels, width, height)) {
		error = "could not write " + file;
		return false;
	}
	image = file;
	return true;
#endif
}

nlohmann::json EditorApp::camera() const
{
	const OrbitCamera& c = m_viewport.camera;
	return { { "target", { c.target.x, c.target.y, c.target.z } }, { "distance", c.distance }, { "yaw", c.yaw },
		{ "pitch", c.pitch }, { "fov", c.fov } };
}

void EditorApp::moveCamera(const CameraMove& move)
{
	m_viewport.stopTurn();	// it would carry the angles on from where they were
	OrbitCamera& c = m_viewport.camera;
	if (move.target) c.target = { (*move.target)[0], (*move.target)[1], (*move.target)[2] };
	if (move.distance) c.distance = std::clamp(*move.distance, OrbitCamera::kMinDistance, OrbitCamera::kMaxDistance);
	if (move.yaw) c.yaw = *move.yaw;
	if (move.pitch) c.pitch = std::clamp(*move.pitch, -gizmo::kMaxPitch, gizmo::kMaxPitch);
}

void EditorApp::groupMarked()
{
	const std::vector<uint32_t> ids = m_doc.selected();
	if (ids.empty()) {
		status("Select tracks first: cmd-click their names", true);
		return;
	}
	std::string group;
	for (int n = 1; group.empty() || m_doc.effect.findGroup(group); ++n)
		group = "Group " + std::to_string(n);
	std::string error;
	if (!m_doc.apply("Group tracks", [&](Effect& e, std::string& why) { return e.setGroup(group, ids, why); }, error))
		status(error, true);
	else
		status("Grouped " + std::to_string(ids.size()) + (ids.size() == 1 ? " track as " : " tracks as ") + group);
}

void EditorApp::changeGroup(const std::string& command, const std::string& name)
{
	const TrackGroup* group = m_doc.effect.findGroup(name);
	if (!group) {
		status("No such group", true);
		return;
	}
	std::string error;
	if (command == "delete-group") {
		if (m_doc.apply("Delete group", [&](Effect& e, std::string&) { return e.removeGroup(name); }, error))
			status("Deleted " + name);
		return;
	}
	const bool add = command == "group-add";
	std::vector<uint32_t> ids = group->tracks;
	for (const uint32_t id : m_doc.selected()) {
		const auto it = std::find(ids.begin(), ids.end(), id);
		if (add && it == ids.end()) ids.push_back(id);
		else if (!add && it != ids.end()) ids.erase(it);
	}
	if (ids == group->tracks)
		status(add ? "Already in " + name : "None of them is in " + name, true);
	else if (ids.empty())
		status("That would leave " + name + " empty: delete it instead", true);
	else if (m_doc.apply(add ? "Add to group" : "Remove from group",
			[&](Effect& e, std::string& why) { return e.setGroup(name, ids, why); }, error))
		status((add ? "Added to " : "Removed from ") + name);
	else
		status(error, true);
}

// ---------------------------------------------------------------------------
// documents and commands
// ---------------------------------------------------------------------------

void EditorApp::openEffect(const std::string& path)
{
	std::string error;
	if (!m_doc.load(path, error)) {
		status("Could not open " + path + ": " + error, true);
		return;
	}
	afterLoad();
	status("Opened " + path);
}

void EditorApp::afterLoad()
{
	++m_documentNo;	// what a client read before no longer holds
	m_player.setViewSolo({});
	m_doc.sel.marked.clear();
	std::string dir = directoryOf(m_doc.path);
	if (m_doc.path.empty())
		dir = m_samplesDir + "/effects/";
	m_assets.clear();
	m_assets.setBaseDir(dir);
	m_player.stop();
	m_player.reset();
	m_list.clear();
	m_player.collect(m_list);
	frameView();
	m_doc.view = TimeView{};
	m_doc.view.pxPerSec = std::clamp(700.f / std::max(m_doc.effect.duration, 0.1f), 40.f, 1000.f);
}

void EditorApp::frameView()
{
	const bool unseen = std::any_of(m_list.batches.begin(), m_list.batches.end(),
		[](const ParticleBatch& b) { return b.streamed != nullptr; });
	if (!unseen) {
		m_viewport.frame(m_list);
		return;
	}
	// Only the GPU knows where its particles are: frame where they would fly
	// if they did not meet. Coming back starts their simulation over.
	RenderList list;
	m_player.setSolve(EffectPlayer::Solve::Nobody);
	m_player.collect(list);
	m_player.setSolve(EffectPlayer::Solve::Renderer);
	m_viewport.frame(list);
}

bool EditorApp::confirmDiscard(const std::string& action)
{
	if (!m_doc.dirty() || m_pendingDiscard == action) {
		m_pendingDiscard.clear();
		return true;
	}
	m_pendingDiscard = action;
	status("Unsaved changes: do it again to discard them (or Save first)", true);
	return false;
}

const std::vector<std::pair<std::string, std::string>>& EditorApp::commandList()
{
	static const std::vector<std::pair<std::string, std::string>> list = {
		{ "new", "start a new effect" },
		{ "open", "open an effect: \"open FILE\" opens that one, alone it asks in the system's file dialog (a menu of effect files in timed runs and with --no-dialogs)" },
		{ "save", "save the effect where it was opened; a new effect asks where (timed runs: the working folder)" },
		{ "save-as", "save the effect under another name: \"save-as FILE\" writes there, alone it asks in the system's file dialog" },
		{ "undo", "undo the last edit" },
		{ "redo", "redo the edit undone last" },
		{ "play", "play or pause" },
		{ "stop", "pause and go back to 0" },
		{ "next-stage", "move on to the next stage" },
		{ "add-stage", "add a stage at the current time" },
		{ "stage-loop", "make the selected stage loop or play once" },
		{ "delete-stage", "delete the selected stage" },
		{ "add-parameter", "add an input a game can set: \"add-parameter NAME\" names it" },
		{ "delete-parameter", "delete a parameter by its name, or its number from 0" },
		{ "add", "show the menu of track types to add" },
		{ "duplicate", "copy the selected track" },
		{ "delete", "delete the selected track" },
		{ "moveup", "move the selected track up" },
		{ "movedown", "move the selected track down" },
		{ "bake", "bake the selected particle track into a cache file" },
		{ "unbake", "turn the selected baked track back into an emitter" },
		{ "export-godot", "bake the effect for Godot: \"export-godot FOLDER\" writes there, alone it asks for the folder in the system's dialog (a menu of folders in timed runs and with --no-dialogs)" },
		{ "addevent", "add an event at the current time to the selected event track" },
		{ "frame", "point the camera at the effect" },
		{ "grid", "show or hide the ground grid" },
		{ "gizmo-move", "viewport gizmo: move" },
		{ "gizmo-rotate", "viewport gizmo: rotate" },
		{ "gizmo-scale", "viewport gizmo: scale" },
		{ "gizmo-space", "viewport gizmo: world or local axes" },
		{ "gizmo-snap", "viewport gizmo: snapping on or off" },
		{ "view-front", "look from the front (also back, left, right, top, bottom)" },
		{ "solo", "show a track alone, or take it out of the solo: \"solo ID\"; the effect is not changed" },
		{ "solo-group", "show one group of tracks alone: \"solo-group NAME\"" },
		{ "solo-clear", "show every track again" },
		{ "mark", "add a track to the selection or take it out: \"mark ID\"" },
		{ "group-marked", "make a group of the selected tracks" },
		{ "group-add", "add the selected tracks to a group: \"group-add NAME\"" },
		{ "group-remove", "take the selected tracks out of a group: \"group-remove NAME\"" },
		{ "delete-group", "delete a group, not its tracks: \"delete-group NAME\"" },
	};
	return list;
}

void EditorApp::command(const std::string& name, const std::vector<std::string>& args)
{
	if (name != "menu" && name.rfind("open", 0) != 0 && name != "new")
		m_pendingDiscard.clear();
	m_inspector.commitEdit();
	Track* track = m_doc.track();

	if (name == "menu") {
		if (args.size() >= 2)
			menuChosen(args[0], std::atoi(args[1].c_str()));
	} else if (name == "new") {
		if (!confirmDiscard(name)) return;
		Effect e;
		e.addTrack(TrackType::Particles, "sparks");
		m_doc.reset(std::move(e), "");
		afterLoad();
		status("New effect");
	} else if (name == "open" && !args.empty() && !args[0].empty()) {
		if (confirmDiscard(name)) openEffect(args[0]);
	} else if (name == "open" && fileDialogs()) {
		if (confirmDiscard(name)) later([this] { openDialog(); });
	} else if (name == "open") {
		m_openChoices.clear();
		std::vector<std::string> labels;
		std::set<std::string> seen;
		std::error_code ec;
		std::vector<fs::path> dirs = { fs::path(m_samplesDir) / "effects", fs::current_path() };
		if (!m_doc.path.empty()) dirs.insert(dirs.begin(), fs::path(m_doc.path).parent_path());
		for (const fs::path& d : dirs) {
			if (!fs::is_directory(d, ec)) continue;
			for (const auto& entry : fs::directory_iterator(d, ec)) {
				if (entry.path().extension() != ".fxeffect") continue;
				const std::string canon = fs::weakly_canonical(entry.path(), ec).string();
				if (!seen.insert(canon).second) continue;
				m_openChoices.push_back(canon);
				labels.push_back(entry.path().filename().string() + "   (" + d.filename().string() + ")");
			}
		}
		if (labels.empty()) status("No .fxeffect files found", true);
		else showMenu("app.open", labels);
	} else if (name == "save" || name == "save-as") {
		const bool as = name == "save-as";
		if (as && !args.empty() && !args[0].empty())
			saveTo(args[0]);
		else if (!as && !m_doc.path.empty())
			saveTo(m_doc.path);
		else if (fileDialogs())
			later([this] { saveDialog(); });
		else if (as)
			status("Save as needs the file in this run: \"save-as FILE.fxeffect\"", true);
		else
			saveTo((fs::current_path() / (slug(m_doc.effect.name) + ".fxeffect")).string());
	} else if (name == "undo" || name == "redo") {
		const bool undo = name == "undo";
		m_doc.commit();	// an edit still open is the step on top
		const std::string label = undo ? m_doc.undoLabel() : m_doc.redoLabel();
		if (!(undo ? m_doc.undo() : m_doc.redo()))
			status(undo ? "Nothing to undo" : "Nothing to redo");
		else
			status((undo ? std::string("Undo") : std::string("Redo")) + (label.empty() ? "" : ": " + label));
	} else if (name == "solo" || name == "mark") {
		const uint32_t id = args.empty() ? 0 : uint32_t(std::strtoul(args[0].c_str(), nullptr, 10));
		if (!m_doc.effect.find(id)) { status(name + " needs the id of a track", true); return; }
		if (name == "mark") {
			m_doc.toggleMark(id);
		} else {
			std::vector<uint32_t> solo = m_player.viewSolo();
			if (auto it = std::find(solo.begin(), solo.end(), id); it != solo.end()) solo.erase(it);
			else solo.push_back(id);
			setViewSolo(std::move(solo));
		}
	} else if (name == "solo-group") {
		const TrackGroup* group = args.empty() ? nullptr : m_doc.effect.findGroup(args[0]);
		if (!group) { status("No such group", true); return; }
		setViewSolo(group->tracks);
		status("Solo " + group->name);
	} else if (name == "solo-clear") {
		setViewSolo({});
	} else if (name == "group-marked") {
		groupMarked();
	} else if (name == "group-add" || name == "group-remove" || name == "delete-group") {
		changeGroup(name, args.empty() ? std::string() : args[0]);
	} else if (name == "play") {
		setPlaying(!m_player.playing());
	} else if (name == "stop") {
		m_player.stop();
	} else if (name == "next-stage") {
		if (m_player.nextStage()) status("Stage " + std::to_string(m_player.stage() + 1) + ": " + m_doc.effect.stages[size_t(m_player.stage())].name);
		else status(m_doc.effect.stages.empty() ? "No stages: double-click the stage strip to add one" : "No next stage", true);
	} else if (name == "add-stage") {
		const float at = args.empty() ? snapTime(m_player.time()) : float(std::atof(args[0].c_str()));
		for (const Stage& s : m_doc.effect.stages)
			if (std::abs(s.start - at) < kMinStageLength) { status("A stage already starts there", true); return; }
		const int i = m_doc.effect.addStage(at);
		m_doc.select(0);
		m_doc.sel.stage = i;
		m_doc.refresh();
		status("Added " + m_doc.effect.stages[size_t(i)].name + " at " + formatNumber(at) + " s");
	} else if (name == "stage-loop" || name == "delete-stage") {
		const int i = args.empty() ? m_doc.sel.stage : std::atoi(args[0].c_str());
		if (i < 0 || i >= int(m_doc.effect.stages.size())) { status("Select a stage first", true); return; }
		if (name == "stage-loop") {
			Stage& s = m_doc.effect.stages[size_t(i)];
			s.loop = !s.loop;
			status(s.name + (s.loop ? " loops" : " plays once"));
		} else {
			status("Deleted " + m_doc.effect.stages[size_t(i)].name);
			m_doc.effect.stages.erase(m_doc.effect.stages.begin() + i);
			m_doc.sel.stage = -1;
		}
		m_doc.refresh();
	} else if (name == "add") {
		showMenu("app.add", { "Particles", "Mesh", "Sound", "Events", "Force", "Collider", "Decal",
			"Ribbon", "Light",
			"Dynamic particles", "Fluid particles" });
	} else if (name == "duplicate") {
		if (!track) { status("Select a track first", true); return; }
		if (Track* copy = m_doc.effect.duplicate(track->id)) {
			m_doc.select(copy->id);
			status("Duplicated " + copy->name);
		}
		m_doc.refresh();
	} else if (name == "delete") {
		if (!track) { status("Select a track first", true); return; }
		const int i = m_doc.effect.indexOf(track->id);
		const std::string n = track->name;
		m_doc.effect.remove(track->id);
		uint32_t next = 0;
		if (!m_doc.effect.tracks.empty())
			next = m_doc.effect.tracks[size_t(std::min(i, int(m_doc.effect.tracks.size()) - 1))].id;
		m_doc.sel = {};
		m_doc.select(next);
		m_doc.refresh();
		status("Deleted " + n);
	} else if (name == "moveup" || name == "movedown") {
		if (!track) return;
		const int i = m_doc.effect.indexOf(track->id);
		const int j = name == "moveup" ? i - 1 : i + 1;
		if (j >= 0 && j < int(m_doc.effect.tracks.size()))
			std::swap(m_doc.effect.tracks[size_t(i)], m_doc.effect.tracks[size_t(j)]);
		m_doc.refresh();
	} else if (name == "bake") {
		bake();
	} else if (name == "export-godot") {
		if (!args.empty() && !args[0].empty()) {
			exportGodot(args[0]);
		} else if (fileDialogs()) {
			later([this] { exportDialog(); });
		} else {
			m_exportChoices.clear();
			std::vector<std::string> labels;
			for (const auto& [dir, label] : godotFolders()) {
				m_exportChoices.push_back(dir);
				labels.push_back(label);
			}
			showMenu("app.export-godot", labels);
		}
	} else if (name == "unbake") {
		if (track && unbakeTrack(*track)) {
			m_doc.refresh();
			status("Back to a dynamic emitter: " + track->name);
		} else {
			status("Select a baked particle track", true);
		}
	} else if (name == "add-parameter") {
		Parameter p;
		if (!args.empty() && !args[0].empty()) p.name = args[0];
		m_doc.effect.parameters.push_back(std::move(p));
		m_doc.effect.settle(&m_doc.sel.stage);	// gives it a name of its own
		m_doc.select(0);
		status("Added " + m_doc.effect.parameters.back().name + ": right-click a track's property to link it");
	} else if (name == "delete-parameter") {
		const int i = args.empty() ? -1 : findParameter(m_doc.effect, args[0]);
		if (i < 0) { status("No such parameter", true); return; }
		status("Deleted " + m_doc.effect.parameters[size_t(i)].name);
		m_doc.effect.parameters.erase(m_doc.effect.parameters.begin() + i);
		m_doc.refresh();
	} else if (name == "addevent") {
		auto* ev = track ? track->as<EventTrackData>() : nullptr;
		if (!ev) { status("Select an event track", true); return; }
		EventKey k;
		k.time = snapTime(std::max(0.f, m_player.time() - track->start));
		k.name = "event" + std::to_string(ev->events.size() + 1);
		ev->events.push_back(k);
		std::stable_sort(ev->events.begin(), ev->events.end(), [](const EventKey& a, const EventKey& b) { return a.time < b.time; });
		m_doc.refresh();
		status("Added event at " + formatNumber(k.time) + " s");
	} else if (name == "frame") {
		frameView();
	} else if (name == "grid") {
		m_viewport.showGrid = !m_viewport.showGrid;
	} else if (name == "gizmo-move" || name == "gizmo-rotate" || name == "gizmo-scale") {
		m_viewport.gizmo.mode = name == "gizmo-move" ? gizmo::Mode::Translate
			: name == "gizmo-rotate" ? gizmo::Mode::Rotate : gizmo::Mode::Scale;
	} else if (name == "gizmo-space") {
		auto& s = m_viewport.gizmo.space;
		s = s == gizmo::Space::World ? gizmo::Space::Local : gizmo::Space::World;
		status(s == gizmo::Space::World ? "Gizmo in world space" : "Gizmo in local space");
	} else if (name.rfind("view-", 0) == 0 && kViewNames.count(name.substr(5))) {
		m_viewport.lookFrom(kViewNames.at(name.substr(5)));
	} else if (name == "gizmo-snap") {
		m_viewport.snap = !m_viewport.snap;
		status(m_viewport.snap ? "Snapping on" : "Snapping off");
	} else {
		status("Unknown command: " + name, true);
	}
}

void EditorApp::bake()
{
	Track* track = m_doc.track();
	if (!track || (track->type() != TrackType::Particles && track->type() != TrackType::BakedParticles)) {
		status("Select a particle track to bake", true);
		return;
	}
	if (m_doc.path.empty()) {
		status("Save the effect first: the cache is written next to it", true);
		return;
	}
	std::string cacheName;
	// Reuse the track's cache name, but only as a plain file name, so an
	// effect file can't make Bake write outside its own folder.
	if (const auto* b = track->as<BakedParticleTrackData>(); b && !b->cacheFile.empty()) {
		const std::string name = fs::path(b->cacheFile).filename().string();
		if (name == b->cacheFile && name != "." && name != ".." && fs::path(name).extension() == ".fxbake")
			cacheName = name;
	}
	if (cacheName.empty())
		cacheName = fs::path(m_doc.path).stem().string() + "_" + slug(track->name) + ".fxbake";
	const std::string cachePath = directoryOf(m_doc.path) + cacheName;
	std::string error;
	const double t0 = glfwGetTime();
	if (!bakeTrack(*track, cachePath, cacheName, error, &m_doc.effect, &m_assets)) {
		status("Bake failed: " + error, true);
		return;
	}
	m_assets.invalidate(cacheName);
	m_doc.refresh();
	char buf[64];
	std::snprintf(buf, sizeof(buf), " (%.0f ms)", (glfwGetTime() - t0) * 1000.0);
	status("Baked " + track->name + " to " + cacheName + buf);
}

bool EditorApp::saveTo(const std::string& path, std::string* why)
{
	auto failed = [&](const std::string& error) {
		status("Save failed: " + error, true);
		if (why) *why = error;
		return false;
	};
	std::error_code ec;
	const std::string dir = directoryOf(path);
	const fs::path from = fs::weakly_canonical(fs::path(m_assets.baseDir().empty() ? "." : m_assets.baseDir()), ec);
	const bool moved = from != fs::weakly_canonical(fs::path(dir.empty() ? "." : dir), ec);
	std::string error;
	if (!moved) {
		if (!m_doc.save(path, error)) return failed(error);
		status("Saved " + path);
#ifdef FXFORGE_NO_VULKAN
	// the page offers the file as a download: the browser's file system
	// is gone with the tab
	EM_ASM({ if (Module.effectSaved) Module.effectSaved(UTF8ToString($0)); }, path.c_str());
#endif
		return true;
	}
	// Written from a copy first: the effect keeps its names if the file
	// cannot be written. Settled first, as Document::save does.
	m_doc.commit();
	Effect copy = m_doc.effect;
	rebaseFiles(copy, m_assets, dir);
	if (!saveEffect(path, copy, error))
		return failed(error);
	// The names change for the whole history, so undo never brings back a
	// name that leads from the old folder.
	m_doc.rewrite([&](Effect& e) { rebaseFiles(e, m_assets, dir); });
	m_doc.markSaved(path);
	m_assets.setBaseDir(dir);
	m_doc.refresh();
	status("Saved " + path);
#ifdef FXFORGE_NO_VULKAN
	// the page offers the file as a download: the browser's file system
	// is gone with the tab
	EM_ASM({ if (Module.effectSaved) Module.effectSaved(UTF8ToString($0)); }, path.c_str());
#endif
	return true;
}

std::string EditorApp::effectsDir() const
{
	if (!m_doc.path.empty()) {
		std::error_code ec;
		return fs::weakly_canonical(fs::path(m_doc.path), ec).parent_path().string();
	}
	return m_fileDir.empty() ? (fs::path(m_samplesDir) / "effects").string() : m_fileDir;
}

void EditorApp::dialogFailed()
{
	m_dialogsOn = false;
	status("The system's file dialog did not open (" + m_dialogs.error() + "): the editor's menus take over", true);
}

void EditorApp::openDialog()
{
	std::string path;
	const Picked got = m_dialogs.open("Open effect", "Open", kEffectFiles, effectsDir(), path);
	if (got == Picked::Failed) {
		dialogFailed();
		command("open");
	} else if (got == Picked::Yes) {
		m_fileDir = fs::path(path).parent_path().string();
		openEffect(path);
	}
}

void EditorApp::saveDialog()
{
	// named after the effect, so a renamed effect gets a file of its new name
	const std::string name = slug(m_doc.effect.name) + ".fxeffect";
	// A new effect has no folder of its own yet: the last one used, or the
	// working folder. Started from the desktop that is the disk's root,
	// where nothing can be saved: the home folder then.
	std::error_code ec;
	fs::path working = fs::current_path(ec);
	if (working == working.root_path() && !homeDir().empty()) working = homeDir();
	const std::string dir = !m_doc.path.empty() || !m_fileDir.empty() ? effectsDir() : working.string();
	std::string path;
	const Picked got = m_dialogs.save("Save effect as", "Save", kEffectFiles, dir, name, path);
	if (got == Picked::Failed) {
		dialogFailed();
	} else if (got == Picked::Yes) {
		std::string extension = fs::path(path).extension().string();
		for (char& c : extension) c = char(std::tolower(static_cast<unsigned char>(c)));
		if (extension != ".fxeffect") path += ".fxeffect";
		m_fileDir = fs::path(path).parent_path().string();
		saveTo(path);
	}
}

void EditorApp::exportDialog()
{
	// start where the last export went, else in the nearest Godot project
	const auto folders = godotFolders();
	std::string path;
	const Picked got = m_dialogs.folder("Export for Godot: choose the folder", "Export", folders.empty() ? std::string() : folders.front().first, path);
	if (got == Picked::Failed) {
		dialogFailed();
		command("export-godot");
	} else if (got == Picked::Yes) {
		// A project's own folder was chosen: the bundle and its files go to
		// its effects folder and leave the project's top level alone.
		std::error_code ec;
		if (fs::exists(fs::path(path) / "project.godot", ec)) path = (fs::path(path) / "effects").string();
		exportGodot(path);
	}
}

void EditorApp::browseFile(const std::string& kind, const std::vector<std::string>& extensions,
	std::function<void(const std::string&)> chosen)
{
	later([this, kind, extensions, chosen = std::move(chosen)] {
		std::string list;
		for (const std::string& e : extensions)
			list += (list.empty() ? "" : ",") + (!e.empty() && e[0] == '.' ? e.substr(1) : e);
		std::error_code ec;
		const fs::path base = fs::weakly_canonical(m_assets.baseDir().empty() ? fs::current_path(ec) : fs::path(m_assets.baseDir()), ec);
		std::string path;
		const Picked got = m_dialogs.open("Choose a " + kind, "Choose", { { kind + " files", list } }, base.string(), path);
		if (got == Picked::Failed) {
			dialogFailed();
		} else if (got == Picked::Yes) {
			// named from the effect's folder, like the files of the menu
			const fs::path there = fs::proximate(fs::weakly_canonical(fs::path(path), ec), base, ec);
			chosen(ec || there.empty() ? path : there.generic_string());
		}
	});
}

std::vector<std::pair<std::string, std::string>> EditorApp::godotFolders() const
{
	std::vector<std::pair<std::string, std::string>> out;
	std::set<std::string> seen;
	std::error_code ec;
	const fs::path home = homeDir();
	auto add = [&](const fs::path& dir, const std::string& note) {
		// its own error: the scan loops below stop on theirs
		std::error_code failed;
		const std::string canon = fs::weakly_canonical(dir, failed).string();
		if (canon.empty() || !seen.insert(canon).second) return;
		// the menu's line: the home folder as ~, to keep it short
		std::string shown = canon;
		const std::string h = home.string();
		if (h.size() > 1 && shown.rfind(h, 0) == 0) shown = "~" + shown.substr(h.size());
		// the menu is 512 units wide at most: a long path keeps its end, cut at a folder
		const size_t most = 48;
		if (shown.size() > most) {
			size_t cut = shown.find_first_of("/\\", shown.size() - most);
			if (cut == std::string::npos) cut = shown.size() - most;
			shown = "..." + shown.substr(cut);
		}
		out.push_back({ canon, note + ":   " + shown });
	};
	if (!m_exportDir.empty()) add(m_exportDir, "last used");
	const fs::path working = fs::current_path(ec);
	const fs::path effectDir = m_doc.path.empty() ? working : fs::path(m_doc.path).parent_path();
	// Godot projects close by: in the effect's folder and the working folder,
	// the two folders above each, and one level into those. The home folder
	// and what is above it are not searched: too much, and not ours to list.
	for (fs::path at : { fs::weakly_canonical(effectDir, ec), fs::weakly_canonical(working, ec) }) {
		for (int up = 0; up < 3 && !at.empty() && at != at.root_path() && at != home; ++up, at = at.parent_path()) {
			if (fs::exists(at / "project.godot", ec)) add(at / "effects", "Godot project");
			int looked = 0;
			for (fs::directory_iterator it(at, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
				it.increment(ec)) {
				if (++looked > 256) break;
				// its own error: one entry that cannot be read must not end the scan
				std::error_code entry;
				const std::string folder = it->path().filename().string();
				if (folder.empty() || folder[0] == '.' || !it->is_directory(entry)) continue;
				if (fs::exists(it->path() / "project.godot", entry)) add(it->path() / "effects", "Godot project " + folder);
			}
		}
	}
	add(effectDir / "godot_export", m_doc.path.empty() ? "in the working folder" : "next to the effect");
	return out;
}

void EditorApp::exportGodot(const std::string& dir)
{
	const std::string name = godotBundleName(m_doc.path.empty() ? slug(m_doc.effect.name) : fs::path(m_doc.path).stem().string());
	GodotBundle bundle;
	std::vector<std::string> written;
	std::string error;
	const double t0 = glfwGetTime();
	// the effect as it is on screen: unsaved edits are exported too
	if (!bakeForGodot(m_doc.effect, m_assets, name, {}, bundle, error) || !writeGodotBundle(bundle, dir, name, written, error)) {
		status("Export for Godot failed: " + error, true);
		return;
	}
	m_exportDir = dir;
	for (const std::string& warning : bundle.warnings)
		std::cerr << "export: " << warning << std::endl;
	char timing[64];
	std::snprintf(timing, sizeof(timing), " (%.0f ms)", (glfwGetTime() - t0) * 1000.0);
	std::string message = "Exported " + name + ".fxbaked for Godot with " + std::to_string(written.size() - 1) + " files to " + dir + timing;
	if (!bundle.warnings.empty())
		message += "; " + std::to_string(bundle.warnings.size()) + (bundle.warnings.size() == 1 ? " warning: " : " warnings, the first: ")
			+ bundle.warnings.front();
	status(message);
}

void EditorApp::menuChosen(const std::string& id, int index)
{
	if (id == "app.open") {
		if (index >= 0 && index < int(m_openChoices.size()) && confirmDiscard("open"))
			openEffect(m_openChoices[size_t(index)]);
	} else if (id == "app.export-godot") {
		if (index >= 0 && index < int(m_exportChoices.size()))
			exportGodot(m_exportChoices[size_t(index)]);
	} else if (id == "app.add") {
		static const TrackType types[] = { TrackType::Particles, TrackType::Mesh, TrackType::Sound, TrackType::Events,
			TrackType::Force, TrackType::Collider, TrackType::Decal, TrackType::Ribbon,
			TrackType::Light };
		static const ParticleSimulation simulations[] = { ParticleSimulation::Dynamic, ParticleSimulation::Fluid };
		const int solved = index - int(std::size(types));
		if (index < 0 || solved >= int(std::size(simulations))) return;
		const Track& t = solved < 0 ? m_doc.effect.addTrack(types[index]) : m_doc.effect.addParticles(simulations[solved]);
		const uint32_t newId = t.id;
		const bool hasGround = std::any_of(m_doc.effect.tracks.begin(), m_doc.effect.tracks.end(),
			[](const Track& other) { return other.type() == TrackType::Collider; });
		m_doc.refresh();
		m_doc.select(newId);
		status("Added " + m_doc.track()->name + (solved >= 0 && !hasGround ? ": it needs a collider track to land on" : ""));
	} else if (id.rfind("timeline.", 0) == 0) {
		m_timeline.menu(id, index);
	} else if (id.rfind("curves.", 0) == 0) {
		m_curves.menu(id, index);
	} else if (id.rfind("inspector.", 0) == 0) {
		m_inspector.menu(id, index);
	}
	m_doc.refresh();
}

// ---------------------------------------------------------------------------
// input
// ---------------------------------------------------------------------------

bool EditorApp::inputStep(const std::string& step, int& wait, std::string& shot)
{
	std::istringstream in(step);
	std::string op;
	in >> op;
	auto modsFrom = [&]() {
		int m = 0;
		std::string w;
		while (in >> w) {
			if (w == "shift") m |= GLFW_MOD_SHIFT;
			else if (w == "cmd") m |= GLFW_MOD_SUPER;
			else if (w == "ctrl") m |= GLFW_MOD_CONTROL;
			else if (w == "alt") m |= GLFW_MOD_ALT;
		}
		return m;
	};
	if (op == "move") {
		double x, y;
		if (!(in >> x >> y)) return false;
		onCursor(x, y);
	} else if (op == "down" || op == "up") {
		int b = 0;
		in >> b;
		onButton(b, op == "down" ? GLFW_PRESS : GLFW_RELEASE, modsFrom());
	} else if (op == "scroll") {
		double d;
		if (!(in >> d)) return false;
		onScroll(d);
	} else if (op == "key" || op == "keydown" || op == "keyrepeat" || op == "keyup") {
		std::string name;
		if (!(in >> name)) return false;
		static const std::pair<const char*, int> named[] = { { "space", GLFW_KEY_SPACE }, { "enter", GLFW_KEY_ENTER },
			{ "esc", GLFW_KEY_ESCAPE }, { "tab", GLFW_KEY_TAB }, { "backspace", GLFW_KEY_BACKSPACE },
			{ "delete", GLFW_KEY_DELETE }, { "left", GLFW_KEY_LEFT }, { "right", GLFW_KEY_RIGHT },
			{ "up", GLFW_KEY_UP }, { "down", GLFW_KEY_DOWN }, { "home", GLFW_KEY_HOME }, { "end", GLFW_KEY_END } };
		int key = -1;
		for (const auto& [n, k] : named)
			if (name == n) key = k;
		if (key < 0 && name.size() == 1 && std::isalnum(static_cast<unsigned char>(name[0])))
			key = std::toupper(static_cast<unsigned char>(name[0]));	// GLFW letters and digits are ASCII
		if (key < 0) return false;
		const int m = modsFrom();
		// keydown and keyup hold a key across other steps; keyrepeat is the
		// system's repeat of a held key
		if (op == "keyrepeat")
			onKey(key, GLFW_REPEAT, m);
		if (op == "key" || op == "keydown")
			onKey(key, GLFW_PRESS, m);
		if (op == "key" || op == "keyup")
			onKey(key, GLFW_RELEASE, m);
	} else if (op == "type") {
		std::string text;
		std::getline(in, text);
		if (!text.empty() && text[0] == ' ') text.erase(0, 1);
		for (unsigned char c : text) onChar(c);
	} else if (op == "wait") {
		if (!(in >> wait)) return false;
	} else if (op == "shot") {
		if (!(in >> shot)) return false;
	} else if (op == "copy") {
		// copy FROM TO: rewrites TO with FROM's bytes (a new modification
		// time, unlike a file system copy), e.g. to edit a reloaded shader
		std::string from, to;
		if (!(in >> from >> to)) return false;
		std::ifstream src(from, std::ios::binary);
		std::ofstream dst(to, std::ios::binary | std::ios::trunc);
		if (src && dst)	// not `dst << rdbuf()`: it fails on an empty file
			std::copy(std::istreambuf_iterator<char>(src), std::istreambuf_iterator<char>(), std::ostreambuf_iterator<char>(dst));
		if (!src || !dst.flush()) {
			std::cerr << "fxforge: could not copy " << from << " to " << to << "\n";
			return false;
		}
	} else if (op == "reload") {
		// reload [SECONDS]: waits for the shader reloader's next cook and
		// takes it (default 60 s); fails if none comes
#if FXFORGE_HOT_RELOAD
		int seconds = 60;
		in >> seconds;
		if (m_shaderStart.valid())
			adoptShaders([this] { return m_shaderStart.get(); });	// its first cook, if still going
		if (!m_shaders) {
			std::cerr << "fxforge: no shader reload in this run (needs --shader-dir)\n";
			return false;
		}
		std::optional<sfx::Reloader::Change> c = m_shaders->wait(std::chrono::seconds(seconds));
		if (!c) {
			std::cerr << "fxforge: no shader cook within " << seconds << " s\n";
			return false;
		}
		applyShaders(c->ok, formatted(c->errors), true);
#else
		std::cerr << "fxforge: reload needs a build with FXFORGE_HOT_RELOAD\n";
		return false;
#endif
	} else {
		return false;
	}
	return true;
}

View* EditorApp::viewFor(const std::string& window)
{
	if (window == "ToolbarBg") return &m_toolbar;
	if (window == "Timeline") return &m_timeline;
	if (window == "Curves") return &m_curves;
	if (window == "Inspector") return &m_inspector;
	if (window == "Viewport" || window == "ViewportOverlay") return &m_viewport;
	return nullptr;
}

void EditorApp::onCursor(double x, double y)
{
	// a move edits only as part of a drag: hovering leaves the effect alone
	noteInput(m_buttonsHeld != 0);
	m_mouse = { float(x), float(y) };
	m_toolbar.setMouse(m_mouse);
	m_viewport.setMouse(m_mouse);
	m_gui.mouseMove(m_mouse.x, m_mouse.y);
	if (m_capture) {
		MouseEvent e;
		e.pos = m_mouse;
		e.button = m_captureButton;
		e.mods = m_mods;
		m_capture->mouseDrag(e);
	}
}

void EditorApp::onButton(int button, int action, int mods)
{
	noteInput(true);
	if (button >= 0 && button < 32) {
		const uint32_t bit = 1u << button;
		m_buttonsHeld = action == GLFW_PRESS ? m_buttonsHeld | bit : m_buttonsHeld & ~bit;
	}
	m_mods = modsOf(mods);
	MouseEvent e;
	e.pos = m_mouse;
	e.button = button;
	e.mods = m_mods;
	if (action == GLFW_PRESS) {
		if (m_capture)
			return;	// one gesture at a time
		const std::string w = m_gui.windowAt(m_mouse.x, m_mouse.y);
		if (m_gui.menuVisible() && w == "#menu") {
			m_gui.mouseButton(button, true);
			return;
		}
		if (w == "PanelTabs") {
			m_gui.hideMenu();
			const Box a = m_gui.area("PanelTabs");
			showCurvesTab(m_mouse.x >= (a.x0 + a.x1) * 0.5f);
			return;
		}
		if (View* v = viewFor(w)) {
			m_gui.hideMenu();
			if (v != &m_inspector)
				m_inspector.commitEdit();
			const double now = glfwGetTime();
			e.doubleClick = button == m_lastClickButton && now - m_lastClick < 0.35 && glm::distance(m_mouse, m_lastClickPos) < 5.f;
			m_lastClick = e.doubleClick ? -1.0 : now;
			m_lastClickPos = m_mouse;
			m_lastClickButton = button;
			m_capture = v;
			m_captureButton = button;
			v->mouseDown(e);
			m_doc.refresh();
			return;
		}
		m_inspector.commitEdit();
		m_gui.mouseButton(button, true);
	} else if (action == GLFW_RELEASE) {
		if (m_capture && button == m_captureButton) {
			View* v = m_capture;
			m_capture = nullptr;
			v->mouseUp(e);
			// a tap on an animated property's name shows its curve: beside
			// the inspector, or on the Curves tab in the narrow layout
			if (v == &m_inspector && m_inspector.takeCurvePick() && m_narrow)
				showCurvesTab(true);
			m_doc.refresh();
			return;
		}
		m_gui.mouseButton(button, false);
	}
}

void EditorApp::onScroll(double dy)
{
	noteInput(true);
	const std::string w = m_gui.windowAt(m_mouse.x, m_mouse.y);
	if (View* v = viewFor(w)) {
		v->wheel(m_mouse, float(dy), m_mods);
		return;
	}
	m_gui.mouseWheel(float(dy));
}

void EditorApp::onKey(int key, int action, int mods)
{
	noteInput(true);
	m_mods = modsOf(mods);
	if (key < 0) {
		// focus lost
		m_mods = {};
		m_menuKeys.clear();
		m_gui.focusLost();
		return;
	}
	// Keys pressed into an open list, until their release: whatever path
	// the release takes, it ends the press here.
	const auto held = std::find_if(m_menuKeys.begin(), m_menuKeys.end(), [key](const MenuKey& k) { return k.key == key; });
	const bool pressedHere = held != m_menuKeys.end();
	// a list shown since the press is another list: it gets nothing of it
	const bool pressedIntoThis = pressedHere && held->list == m_menuShown;
	if (action == GLFW_RELEASE && pressedHere)
		m_menuKeys.erase(held);
	if (m_gui.textInputActive()) {
		m_gui.key(key, action != GLFW_RELEASE);
		return;
	}
	// An open list takes the keyboard: Enter chooses on the release, as a
	// click does. It gets only the keys pressed into it, with their repeats
	// and release: a key held since before the list opened (Space playing,
	// or held on from an earlier list) would choose the item under the mouse
	// when let go, and the system repeats a held key, so a repeat starts
	// nothing. The keys it has no use for go nowhere, so Delete or an arrow
	// cannot change the effect behind the list.
	if (m_gui.menuVisible()) {
		if (action == GLFW_PRESS) {
			if (pressedHere)
				held->list = m_menuShown;	// its release went missing
			else
				m_menuKeys.push_back({ key, m_menuShown });
			m_gui.key(key, true);
		} else if (pressedIntoThis) {
			m_gui.key(key, action != GLFW_RELEASE);
		}
		return;
	}
	// A key still held from an open list that has since closed (a click
	// chose, Esc closed it): its repeats belong to the list, not the effect.
	if (action == GLFW_RELEASE || (action == GLFW_REPEAT && pressedHere))
		return;
	if (m_inspector.wantsKeyboard()) {
		m_inspector.key(key, m_mods);
		m_doc.refresh();
		return;
	}
	const bool cmd = m_mods.command();
	switch (key) {
	case GLFW_KEY_SPACE: command("play"); break;
	case GLFW_KEY_HOME: command("stop"); break;
	case GLFW_KEY_ESCAPE:
		m_gui.hideMenu();
		m_doc.sel.key = -1;
		m_doc.sel.event = -1;
		break;
	case GLFW_KEY_Z:
		if (cmd) command(m_mods.shift ? "redo" : "undo");
		break;
	case GLFW_KEY_Y:
		if (cmd) command("redo");
		break;
	case GLFW_KEY_S:
		if (cmd) command(m_mods.shift ? "save-as" : "save");
		break;
	case GLFW_KEY_O:
		if (cmd) command("open");
		break;
	case GLFW_KEY_N:
		command(cmd ? "new" : "next-stage");
		break;
	case GLFW_KEY_D:
		if (cmd) command("duplicate");
		break;
	case GLFW_KEY_F: command("frame"); break;
	case GLFW_KEY_G: command("grid"); break;
	case GLFW_KEY_W: if (!cmd) command("gizmo-move"); break;
	case GLFW_KEY_E:
		if (!cmd) command("gizmo-rotate");
		else if (action != GLFW_REPEAT) command("export-godot");	// once a press, not on every repeat
		break;
	case GLFW_KEY_R: if (!cmd) command("gizmo-scale"); break;
	case GLFW_KEY_X: if (!cmd && action != GLFW_REPEAT) command("gizmo-space"); break;	// a toggle: no repeats
	// numpad-style views, as in Blender; shift looks from the other side
	case GLFW_KEY_1: if (!cmd) command(m_mods.shift ? "view-back" : "view-front"); break;
	case GLFW_KEY_3: if (!cmd) command(m_mods.shift ? "view-left" : "view-right"); break;
	case GLFW_KEY_7: if (!cmd) command(m_mods.shift ? "view-bottom" : "view-top"); break;
	case GLFW_KEY_B:
		if (cmd) command("bake");
		break;
	case GLFW_KEY_LEFT:
	case GLFW_KEY_RIGHT: {
		const float step = m_mods.shift ? 0.25f : 1.f / 30.f;
		seek(std::clamp(m_player.time() + (key == GLFW_KEY_LEFT ? -step : step), 0.f, m_doc.effect.duration));
		break;
	}
	case GLFW_KEY_DELETE:
	case GLFW_KEY_BACKSPACE: {
		// the most specific selection goes first: key, event, track
		const Property* p = m_doc.prop();
		if (p && isCurve(*p) && m_doc.sel.key >= 0 && m_doc.sel.key < int(keyCount(*p))) {
			removeKey(*p, size_t(m_doc.sel.key));
			m_doc.sel.key = -1;
		} else if (Track* t = m_doc.track(); t && t->as<EventTrackData>() && m_doc.sel.event >= 0) {
			auto& evs = t->as<EventTrackData>()->events;
			evs.erase(evs.begin() + m_doc.sel.event);
			m_doc.sel.event = -1;
		} else if (m_doc.sel.track == 0 && m_doc.sel.stage >= 0) {
			command("delete-stage");
		} else {
			command("delete");
		}
		m_doc.refresh();
		break;
	}
	default: break;
	}
}

void EditorApp::onChar(unsigned codepoint)
{
	noteInput(true);
	if (m_gui.textInputActive()) {
		m_gui.character(codepoint);
		return;
	}
	if (m_gui.menuVisible())
		return;	// an open list takes the keyboard (onKey)
	if (m_inspector.wantsKeyboard())
		m_inspector.character(codepoint);
}

} // namespace fx
