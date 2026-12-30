#pragma once

// How the browser build draws a frame: WebGPU when the browser has it, and
// WebGL 2 when it has no WebGPU or no adapter for it (Linux Chrome and
// Firefox, for now). The player asks for one at start and draws through it:
//
//   beginFrame, prepareScene, drawScene, endFrame
//
// Built with FXWEB_GUI (the editor), a backend also makes the gamegui render
// device that draws over the scene in the same frame:
//
//   beginFrame, prepareScene, (gui update), drawScene, (gui render), endFrame
//
// Both give the same picture: ScenePlanner decides what the scene draws, and
// WebGL 2's shaders port the Slang that WebGPU's are cooked from.

#include "scene_plan.h"

#ifdef FXWEB_GUI
#include <guilib/guilib.h>
#endif

#include <memory>
#include <string>

namespace fx::web {

class Backend {
public:
	virtual ~Backend() = default;

	/// "WebGPU" or "WebGL 2"
	virtual const char* name() const = 0;
#ifdef FXWEB_GUI
	/// The gamegui device that draws into this backend's frames.
	virtual std::shared_ptr<gui::RenderDevice> createGuiDevice(gui::filesystem_ptr fs) = 0;
#endif

	/// Starts a frame `width` x `height` device pixels big, cleared to
	/// `clear`; false when there is nothing to draw in this time.
	virtual bool beginFrame(uint32_t width, uint32_t height, glm::vec3 clear) = 0;
	/// Uploads what the scene needs (SceneFrame::width and height are the frame's).
	virtual void prepareScene(const SceneFrame& frame) = 0;
	/// Draws the prepared scene.
	virtual void drawScene() = 0;
	/// Ends the frame and shows it.
	virtual void endFrame() = 0;

	virtual uint32_t width() const = 0;
	virtual uint32_t height() const = 0;
	/// Draw calls of the last drawScene().
	virtual size_t drawCalls() const = 0;
};

/// The WebGPU backend when requestWebGpu() found a device and the canvas
/// takes it, else WebGL 2. Null with `error` when neither works; the page
/// then hears Module.noGraphics().
std::unique_ptr<Backend> createBackend(std::string& error);

} // namespace fx::web
