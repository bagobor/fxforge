#pragma once

// The editor: owns the window, the Vulkan context, the 3D renderer, the
// gamegui host, the player and the document, routes input between gamegui
// and the custom views, and runs the commands of the toolbar, menus and
// shortcuts.

#include "core/assets.h"
#include "core/audio.h"
#include "core/player.h"
#include "editor/curve_view.h"
#include "editor/editor_state.h"
#include "editor/gui_host.h"
#include "editor/inspector.h"
#include "editor/timeline_view.h"
#include "editor/toolbar_view.h"
#include "editor/viewport_view.h"
#include "render/viewport_renderer.h"
#include "render/vk_context.h"

#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

struct GLFWwindow;

namespace sfx {
class Reloader;
}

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
};

class EditorApp : public EditorServices {
public:
	EditorApp();
	~EditorApp() override;

	int run(const EditorOptions& options);

	/// The names command() takes, each with a line on what it does: for
	/// --cmd, --list-commands and anything that drives the editor.
	static const std::vector<std::pair<std::string, std::string>>& commandList();

	// EditorServices
	Document& doc() override { return m_doc; }
	float time() const override { return m_player.time(); }
	float crossfadeTime() const override { return m_player.crossfading() ? m_player.crossfadeTime() : -1.f; }
	void seek(float t) override;
	bool playing() const override { return m_player.playing(); }
	void showMenu(const std::string& id, const std::vector<std::string>& items) override;
	void status(const std::string& message, bool error = false) override;
	void command(const std::string& name, const std::vector<std::string>& args = {}) override;
	std::vector<std::string> listFiles(const std::vector<std::string>& extensions) override;

	// input (from GLFW, or from EditorOptions::input)
	void onCursor(double x, double y);
	void onButton(int button, int action, int mods);
	void onScroll(double dy);
	void onKey(int key, int action, int mods);
	void onChar(unsigned codepoint);

private:
	bool init(const EditorOptions& o, std::string& error);
	void shutdown();
	void frame(float dt, bool capture);
	void layout();
	void draw(const std::string& panel, const Box& area);
	void drawToolbar(Painter& p, const Box& area);
	VkRect2D viewportPixels(float left, float top, float right, float bottom) const;
	void menuChosen(const std::string& id, int index);
	View* viewFor(const std::string& window);
	void openEffect(const std::string& path);
	void afterLoad();
	bool confirmDiscard(const std::string& action);
	void bake();
	void updateTitle();
	/// Runs one scripted input step; false when it is malformed or fails.
	bool inputStep(const std::string& step, int& wait, std::string& shot);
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
	vk::Context m_ctx;
	std::unique_ptr<ViewportRenderer> m_renderer;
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
	float m_pixelScale = 1.f;

	// input
	bool m_liveInput = true;	///< false in timed runs: only scripted input
	bool m_scriptRunning = false;	///< scripted input steps are left to run
	glm::vec2 m_mouse{ 0.f };
	Modifiers m_mods;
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

	std::vector<std::string> m_openChoices;
	float m_fps = 0.f;
	std::string m_title;

	// shader hot reload
	std::future<std::unique_ptr<sfx::Reloader>> m_shaderStart;	///< its first cook, off the main thread
	std::unique_ptr<sfx::Reloader> m_shaders;
	std::vector<std::string> m_shaderErrors;	///< why the last change was not taken; on screen until one is
};

} // namespace fx
