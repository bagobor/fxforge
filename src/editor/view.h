#pragma once

// What the custom-drawn editor views share: the services the app gives them
// and the input they get. Views draw with a Painter in window units.

#include "editor/draw2d.h"
#include "editor/editor_state.h"

#include <glm/glm.hpp>

#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace fx {

struct Modifiers {
	bool shift = false, ctrl = false, alt = false, super = false;
	bool command() const { return ctrl || super; }
};

struct MouseEvent {
	glm::vec2 pos{ 0.f };
	int button = 0;			///< 0 left, 1 right, 2 middle
	bool doubleClick = false;
	Modifiers mods;
};

/// Implemented by the app.
class EditorServices {
public:
	virtual ~EditorServices() = default;
	virtual Document& doc() = 0;
	virtual float time() const = 0;		///< effect time of the player
	/// During a loop crossfade, the effect time of the lap fading in; else -1.
	virtual float crossfadeTime() const { return -1.f; }
	virtual void seek(float t) = 0;		///< pauses and jumps
	virtual bool playing() const = 0;
	/// In the view solo: tracks picked to be looked at, not saved.
	virtual bool soloed(uint32_t id) const = 0;
	/// Whether the viewport draws the track and the speakers play it.
	virtual bool shown(const Track& t) const = 0;
	/// A context menu at the mouse; the choice comes back through
	/// View::menu with the same id.
	virtual void showMenu(const std::string& id, const std::vector<std::string>& items) = 0;
	/// The same list as the drop-down of the field at `anchor`: under it and
	/// as wide.
	virtual void showDropdown(const std::string& id, const std::vector<std::string>& items, const Box& anchor) = 0;
	virtual void status(const std::string& message, bool error = false) = 0;
	virtual void command(const std::string& name, const std::vector<std::string>& args = {}) = 0;
	/// Files with one of the extensions, for file pickers (names relative
	/// to the effect's folder where they can be).
	virtual std::vector<std::string> listFiles(const std::vector<std::string>& extensions) = 0;
	/// Whether this run shows the system's file dialogs. Timed and scripted
	/// runs do not: nobody is there to answer one.
	virtual bool fileDialogs() const = 0;
	/// The system's dialog for a file of `kind` ("texture", "model") with
	/// one of the extensions. `chosen` gets the file, named as listFiles()
	/// names them, after the user picks one; it is not called otherwise.
	virtual void browseFile(const std::string& kind, const std::vector<std::string>& extensions,
		std::function<void(const std::string&)> chosen) = 0;
};

class View {
public:
	explicit View(EditorServices& app) : m_app(app) {}
	virtual ~View() = default;

	virtual void draw(Painter& p, const Box& area) = 0;
	virtual void mouseDown(const MouseEvent&) {}
	/// The mouse moved while a button went down in this view.
	virtual void mouseDrag(const MouseEvent&) {}
	virtual void mouseUp(const MouseEvent&) {}
	virtual void wheel(glm::vec2 /*pos*/, float /*delta*/, const Modifiers&) {}
	virtual void menu(const std::string& /*id*/, int /*index*/) {}
	/// Keys while the view has the keyboard (an inline text edit).
	virtual bool wantsKeyboard() const { return false; }
	virtual bool key(int /*glfwKey*/, const Modifiers&) { return false; }
	virtual bool character(unsigned /*codepoint*/) { return false; }

	const Box& area() const { return m_area; }

protected:
	EditorServices& m_app;
	Box m_area;
};

/// Snaps a time to 1/60 s.
inline float snapTime(float t) { return std::round(t * 60.f) / 60.f; }

/// Short number text: "1.25", "-0.5", "40".
std::string formatNumber(float v, int maxDecimals = 3);
/// A tick spacing of 1, 2 or 5 times a power of ten that leaves at least
/// `minPx` pixels between ticks.
float tickStep(float pxPerUnit, float minPx);

} // namespace fx
