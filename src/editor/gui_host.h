#pragma once

// Hosts gamegui on the editor's Vulkan context, or on any gamegui render
// device the caller makes (a WebGPU one in a browser build, compiled with
// FXFORGE_NO_VULKAN): its file system and log, render device, renderer and
// System; translates GLFW input into gamegui
// events; and gives the layout's Lua scripts an `fx` table that calls back
// into C++:
//   fx.cmd(name, ...)   a toolbar or menu command
//   fx.draw(panel)      On_Draw of a custom-drawn panel
//   fx.menu(id, index)  a context menu item was chosen (index from 0)

#include "editor/draw2d.h"
#ifndef FXFORGE_NO_VULKAN
#include "render/vk_context.h"
#endif

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gui {
class System;
class Renderer;
class Image;
class Imageset;
class Font;
class WindowBase;
struct RenderDevice;
struct filesystem;
namespace vulkan_platform { class RenderDeviceVulkan; }
}

namespace fx {

class GuiHost {
public:
	using CommandFn = std::function<void(const std::string& name, const std::vector<std::string>& args)>;
	using DrawFn = std::function<void(const std::string& panel, const Box& area)>;

	GuiHost();
	~GuiHost();

	/// `dataDirs`: searched in order for every GUI file (the editor's own
	/// data first, then gamegui's skin, fonts and base widgets).
#ifndef FXFORGE_NO_VULKAN
	bool init(vk::Context& ctx, const std::vector<std::string>& dataDirs, int width, int height, float pixelScale,
		std::string& error);
#endif
	/// Makes a render device that reads files through the host's file system.
	using DeviceFactory = std::function<std::shared_ptr<gui::RenderDevice>(std::shared_ptr<gui::filesystem> fs)>;
	/// Over a render device the caller makes and drives: it begins and ends
	/// the device's frames itself, around update() and render().
	bool init(const DeviceFactory& makeDevice, const std::vector<std::string>& dataDirs, int width, int height,
		float pixelScale, std::string& error);
	void shutdown();

	void setCommandHandler(CommandFn f) { m_onCommand = std::move(f); }
	void setDrawHandler(DrawFn f) { m_onDraw = std::move(f); }

	bool loadLayout(const std::string& file);
	void resize(int width, int height);
	/// The window has `scale` pixels per unit now (another display, the
	/// browser's zoom): draws the glyphs again at that density. Call once a
	/// frame, before beginFrame. False while it waits for the window to rest
	/// first: it needs more frames then.
	bool setPixelScale(float scale);

	// per frame, inside the context's render pass
#ifndef FXFORGE_NO_VULKAN
	void beginFrame(VkCommandBuffer cmd, uint32_t frameIndex, VkExtent2D extent);
#endif
	void update(float dt);	///< tick + draw (runs On_Draw handlers)
	void render();			///< submits the GUI, running after-render callbacks
#ifndef FXFORGE_NO_VULKAN
	void endFrame();
	VkCommandBuffer commandBuffer() const;
#endif

	// input, in window units; true when gamegui used it
	bool mouseMove(float x, float y);
	bool mouseButton(int button, bool down);	///< 0 left, 1 right, 2 middle (GLFW order)
	bool mouseWheel(float delta);
	bool key(int glfwKey, bool down);
	bool character(unsigned codepoint);
	void focusLost();
	/// The gui draws a mouse cursor of its own. A window with a real mouse
	/// already shows the system's, so it turns this one off; a scripted run
	/// keeps it, to show in its pictures where the script's mouse is.
	void showCursor(bool on);

	/// The name of the topmost gamegui window under a point ("" for none).
	std::string windowAt(float x, float y) const;
	/// Whether a gamegui text box has the keyboard.
	bool textInputActive() const;
	bool menuVisible() const;
	/// Whether a gamegui animation has frames left to draw.
	bool animating() const;
	void hideMenu();
	/// Shows the context menu at the mouse; picking an item calls
	/// fx.menu(id, index).
	/// At the mouse; with `anchor`, as that field's drop-down list.
	void showMenu(const std::string& id, const std::vector<std::string>& items, const Box* anchor = nullptr);

	bool exec(const std::string& lua, const std::string& chunkName = "editor");
	gui::WindowBase* find(const std::string& name) const;
	void setText(const std::string& window, const std::string& text);
	void setArea(const std::string& window, const Box& b);
	/// Shows or hides a window: a hidden one draws nothing and takes no clicks.
	void setVisible(const std::string& window, bool visible);
	Box area(const std::string& window) const;	///< in root (window) coordinates

	gui::System& system() { return *m_system; }
	gui::Renderer& renderer() { return *m_renderer; }
	float pixelScale() const { return m_pixelScale; }

	/// A painter set up for the GUI renderer and clipped to `clip`.
	Painter painter(const Box& clip);

	// used by the Lua functions
	void dispatchCommand(const std::string& name, const std::vector<std::string>& args);
	void dispatchDraw(const std::string& panel);

private:
	void installLua();

	struct Fs;
	struct Log;
	std::shared_ptr<Fs> m_fs;
	std::unique_ptr<Log> m_log;
	std::shared_ptr<gui::RenderDevice> m_device;
	gui::vulkan_platform::RenderDeviceVulkan* m_vulkan = nullptr;	///< m_device, when init() made it
	std::shared_ptr<gui::Renderer> m_renderer;
	std::shared_ptr<gui::System> m_system;
	std::unique_ptr<gui::Imageset> m_imageset;
	const gui::Image* m_white = nullptr;
	std::unique_ptr<ShapeImages> m_shapes;
	gui::Font* m_font = nullptr;
	gui::Font* m_small = nullptr;
	float m_pixelScale = 1.f;	///< what the glyphs are drawn for
	float m_wantedScale = 0.f;	///< the window's, as of the last frame
	int m_scaleHeld = 0;	///< frames m_wantedScale has stayed the same
	int m_width = 0, m_height = 0;
	float m_mouseX = 0.f, m_mouseY = 0.f;

	CommandFn m_onCommand;
	DrawFn m_onDraw;
};

} // namespace fx
