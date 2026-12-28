#pragma once

// The editor: owns the window, the Vulkan context, the 3D renderer, the
// gamegui host, the player and the document, routes input between gamegui
// and the custom views, and runs the commands of the toolbar, menus and
// shortcuts.
//
// Compiled with FXFORGE_NO_VULKAN (the browser build, web/), it draws
// through web::Backend instead: WebGPU or WebGL 2, the 3D in the viewport
// panel's rect and gamegui over it, one frame per animation frame.

#include "core/assets.h"
#include "core/audio.h"
#include "core/live_ipc.h"
#include "core/player.h"
#include "editor/curve_view.h"
#include "editor/editor_state.h"
#include "editor/file_dialog.h"
#include "editor/gui_host.h"
#include "editor/inspector.h"
#include "editor/live_commands.h"
#include "editor/timeline_view.h"
#include "editor/toolbar_view.h"
#include "editor/viewport_view.h"
#ifndef FXFORGE_NO_VULKAN
#include "render/viewport_renderer.h"
#include "render/vk_context.h"
#else
#include "render/line_vertex.h"
#endif

#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct GLFWwindow;

namespace sfx {
class Reloader;
}

#ifdef FXFORGE_NO_VULKAN
namespace fx::web {
class Backend;
}
#endif

namespace fx {

struct EditorOptions {
	std::string effect;			///< file to open
	float time = -1.f;			///< seek here after loading
	int frames = 0;				///< quit after this many frames (0 = run)
	std::string screenshot;		///< PNG of the last frame
	bool mute = false;
	bool play = false;
	int select = -1;			///< track index to select
	std::string curve;			///< property id for the curve view
	std::vector<std::string> commands;	///< run after loading, in order
	bool camera = false;		///< use the view below instead of framing the effect
	glm::vec3 cameraTarget{ 0.f };
	float cameraDistance = 7.f, cameraYaw = 35.f, cameraPitch = 22.f;
	int width = 1440, height = 900;
	/// No window: the editor draws to an offscreen image `scale` times the
	/// size above, and needs no display. Always a timed run.
	bool headless = false;
	float scale = 1.f;
	/// A video of the timed run, every frame of it (see core/video.h for the
	/// formats), played at `fps` frames a second.
	std::string record;
	int fps = 30;
	bool validation = false;
	std::string renderer;		///< viewport backend; empty = the default
	/// Scripted input, one step per frame, before the frame's update:
	/// "move X Y", "down B", "up B", "click X Y [B] [mods]" and
	/// "dbl X Y" (expanded to move, down, up on separate frames),
	/// "scroll D", "key NAME [shift|cmd|alt]...", "type TEXT", "wait N",
	/// "shot FILE.png". Coordinates in window units, B 0 left 1 right 2 middle.
	std::vector<std::string> input;
	/// Shader hot reload (FXFORGE_HOT_RELOAD builds): the folder with
	/// fx.slang. Empty: the source tree's, and only in interactive runs.
	std::string shaderDir;
	/// The editor's own menus in place of the system's file dialogs. Timed
	/// and headless runs never show a dialog, with or without this.
	bool noDialogs = false;
	/// Whether local clients may talk to the window (core/live_ipc.h).
	/// Unset: a window that stays open listens, timed and headless runs do not.
	std::optional<bool> listen;
};

class EditorApp : public EditorServices, public LiveHost {
public:
	EditorApp();
	~EditorApp() override;

	int run(const EditorOptions& options);

	/// The names command() takes, each with a line on what it does: for
	/// --cmd, --list-commands and anything that drives the editor.
	static const std::vector<std::pair<std::string, std::string>>& commandList();

	// EditorServices and LiveHost
	Document& doc() override { return m_doc; }
	float time() const override { return m_player.time(); }
	float crossfadeTime() const override { return m_player.crossfading() ? m_player.crossfadeTime() : -1.f; }
	void seek(float t) override;
	bool playing() const override { return m_player.playing(); }
	void showMenu(const std::string& id, const std::vector<std::string>& items) override;
	void showDropdown(const std::string& id, const std::vector<std::string>& items, const Box& anchor) override;
	void status(const std::string& message, bool error = false) override;
	void command(const std::string& name, const std::vector<std::string>& args = {}) override;
	std::vector<std::string> listFiles(const std::vector<std::string>& extensions) override;
	bool fileDialogs() const override { return m_dialogsOn && !m_scriptRunning; }
	void browseFile(const std::string& kind, const std::vector<std::string>& extensions,
		std::function<void(const std::string&)> chosen) override;
	bool soloed(uint32_t id) const override;
	bool shown(const Track& t) const override { return m_player.shown(t); }

	// LiveHost
	std::string documentId() const override { return "D" + std::to_string(m_documentNo); }
	void setPlaying(bool on) override;
	std::vector<uint32_t> viewSolo() const override { return m_player.viewSolo(); }
	void setViewSolo(std::vector<uint32_t> ids) override { m_player.setViewSolo(std::move(ids)); }
	nlohmann::json camera() const override;
	void moveCamera(const CameraMove& move) override;
	// an open list will act on the selection or the playhead when picked from
	bool editing() const override { return m_capture != nullptr || m_inspector.wantsKeyboard() || m_gui.menuVisible(); }
	bool focused() const override;
	void endField() override
	{
		m_inspector.commitEdit();
		m_gui.hideMenu();
	}
	bool save(std::string& error) override { return saveTo(m_doc.path, &error); }
	bool snapshot(std::string& image, uint32_t& width, uint32_t& height, std::string& error) override;

#ifdef FXFORGE_NO_VULKAN
	/// One animation frame of the browser build's loop (see run()).
	void webStep();
	bool unsaved() const { return m_doc.dirty(); }
#endif

	// input (from GLFW, or from EditorOptions::input)
	void onCursor(double x, double y);
	void onButton(int button, int action, int mods);
	void onScroll(double dy);
	void onKey(int key, int action, int mods);
	void onChar(unsigned codepoint);

private:
	bool init(const EditorOptions& o, std::string& error);
	void shutdown();
	/// Draws a frame; false when there is nothing to draw on. `bare`: the 3D
	/// alone, with no gizmo lines and none of the GUI over it.
	bool frame(float dt, bool capture, bool bare = false);
	void layout();
	void draw(const std::string& panel, const Box& area);
	void drawToolbar(Painter& p, const Box& area);
	/// The Inspector and Curves tabs of the narrow layout.
	void drawPanelTabs(Painter& p, const Box& area);
	void showCurvesTab(bool curves);
#ifndef FXFORGE_NO_VULKAN
	VkRect2D viewportPixels(float left, float top, float right, float bottom) const;
#else
	/// x, y, width, height in the frame's pixels
	glm::ivec4 viewportPixels(float left, float top, float right, float bottom) const;
#endif
	void menuChosen(const std::string& id, int index);
	View* viewFor(const std::string& window);
	void openEffect(const std::string& path);
	/// Saves to `path`. In a new folder the effect's files keep their places:
	/// their names are rewritten to lead there from the new one.
	bool saveTo(const std::string& path, std::string* why = nullptr);
	bool openLive();
	/// Answers what local clients have asked since the last frame.
	void serveLive();
	void groupMarked();
	/// "group-add", "group-remove" (the selected tracks) or "delete-group".
	void changeGroup(const std::string& command, const std::string& name);
	// The system's dialogs. Each blocks until it is closed, so a command
	// asks for one with later() and the frame loop opens it.
	void later(std::function<void()> dialog) { m_dialog = std::move(dialog); }
	void openDialog();
	void saveDialog();
	void exportDialog();
	/// A dialog that could not open: says why and goes back to the menus
	/// for the rest of the run.
	void dialogFailed();
	/// Where a dialog for effect files starts.
	std::string effectsDir() const;
	void afterLoad();
	/// Points the camera at everything the effect shows now.
	void frameView();
	bool confirmDiscard(const std::string& action);
	void bake();
	/// Bakes the effect as it stands, saved or not, into `dir` for Godot.
	void exportGodot(const std::string& dir);
	/// Where an export for Godot can go, each with the line its menu shows:
	/// the folder used last, the effects folder of Godot projects near the
	/// effect and the working folder, and a folder next to the effect.
	std::vector<std::pair<std::string, std::string>> godotFolders() const;
	void updateTitle();
	/// Runs one scripted input step; false when it is malformed or fails.
	bool inputStep(const std::string& step, int& wait, std::string& shot);
	/// True while the window changes without input (playing, a drag, a fade).
	bool busy(double now) const;
	/// How long an idle wait may last: kIdleWait, or less when a fade is due.
	double idleTimeout(double now) const;
	/// Records input for busy(); mayEdit also lets this frame commit an undo step.
	void noteInput(bool mayEdit);
	// shader hot reload (no-ops without FXFORGE_HOT_RELOAD)
	void startShaderReload(const EditorOptions& o);
	/// Takes a finished cook of fx.slang, if there is one.
	void pollShaders();
	/// Takes the reloader `make` returns (or rethrows) and its first cook;
	/// reload stays off if it throws.
	void adoptShaders(const std::function<std::unique_ptr<sfx::Reloader>()>& make);
	/// New pipelines from the reloader's package, or `errors` on screen.
	void applyShaders(bool ok, const std::vector<std::string>& errors, bool announce);

	GLFWwindow* m_window = nullptr;
#ifndef FXFORGE_NO_VULKAN
	vk::Context m_ctx;
	std::unique_ptr<ViewportRenderer> m_renderer;
#else
	std::unique_ptr<web::Backend> m_web;
	std::shared_ptr<const Model> m_ground;	///< vsd's ground, under the grid
	std::vector<LineVertex> m_grid;
	std::vector<LineVertex> m_sceneLines;	///< the grid, then the gizmos
	double m_webLast = 0.0, m_webFpsTime = 0.0;	///< glfwGetTime() of the last frame, of the fps count's start
	int m_webFpsFrames = 0;
	bool m_webWasIdle = false;
#endif
	std::vector<LineVertex> m_gizmoLines;
	GuiHost m_gui;
	AssetCache m_assets;
	AudioEngine m_audio;
	EffectPlayer m_player;
	Document m_doc;
	RenderList m_list;
	RenderList m_preload;	///< every mesh the effect can draw, for the viewport to get ready

	ToolbarView m_toolbar{ *this };
	TimelineView m_timeline{ *this };
	CurveView m_curves{ *this };
	Inspector m_inspector{ *this };
	ViewportView m_viewport{ *this };

	std::string m_samplesDir;
	int m_width = 0, m_height = 0;		///< window units
	/// The window is too narrow for the side inspector (a phone): the panels
	/// stack, and Inspector and Curves share the bottom behind tabs.
	bool m_narrow = false;
	bool m_curvesTab = false;			///< in the narrow layout, Curves shows
	float m_pixelScale = 1.f;

	// input
	bool m_liveInput = true;	///< false in timed runs: only scripted input
	bool m_scriptRunning = false;	///< scripted input steps are left to run
	uint64_t m_inputEvents = 1;	///< counts input handled; starts ahead so the first frame commits
	uint64_t m_committedInput = 0;	///< m_inputEvents at the last commit
	bool m_redraw = true;	///< an idle wake has something to draw
	double m_lastInput = 0.0;	///< glfwGetTime() of the last input
	uint32_t m_buttonsHeld = 0;	///< mouse buttons down, one bit each
	glm::vec2 m_mouse{ 0.f };
	Modifiers m_mods;
	/// A key whose press went to an open list, and which list: the count of
	/// lists shown when it was pressed.
	struct MenuKey {
		int key;
		unsigned list;
	};
	std::vector<MenuKey> m_menuKeys;	///< held keys pressed into a list
	unsigned m_menuShown = 0;	///< lists shown so far (showMenu, showDropdown)
	View* m_capture = nullptr;
	int m_captureButton = -1;
	double m_lastClick = -1.0;
	glm::vec2 m_lastClickPos{ 0.f };
	int m_lastClickButton = -1;

	// status line
	std::string m_status;
	bool m_statusError = false;
	double m_statusTime = 0.0;
	std::string m_pendingDiscard;

	FileDialogs m_dialogs;
	bool m_dialogsOn = false;			///< an interactive run on a real window
	std::function<void()> m_dialog;		///< the dialog to open before the next frame
	bool m_inDialog = false;			///< a dialog is up: the window takes no new presses
	std::string m_fileDir;				///< the folder of the last effect opened or saved in a dialog

	std::vector<std::string> m_openChoices;
	std::vector<std::string> m_exportChoices;
	std::string m_exportDir;	///< where the last export for Godot went
	float m_fps = 0.f;
	std::string m_title;

	// local clients
	live::Server m_live;
	std::string m_session;	///< empty while the window does not listen
	int m_documentNo = 0;	///< counts the documents this window has held

	// shader hot reload
	std::future<std::unique_ptr<sfx::Reloader>> m_shaderStart;	///< its first cook, off the main thread
	std::unique_ptr<sfx::Reloader> m_shaders;
	std::vector<std::string> m_shaderErrors;	///< why the last change was not taken; on screen until one is
};

} // namespace fx
