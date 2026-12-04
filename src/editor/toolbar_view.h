#pragma once

// The toolbar: dark icon buttons in groups, drawn with the editor's theme
// like the other views. A click runs an editor command; buttons whose
// command can't run now (nothing to undo, no track selected) are dimmed.

#include "editor/view.h"

#include <string>
#include <vector>

namespace fx {

class ToolbarView : public View {
public:
	explicit ToolbarView(EditorServices& app);

	void draw(Painter& p, const Box& area) override;
	void mouseDown(const MouseEvent& e) override;
	void mouseUp(const MouseEvent& e) override;

	/// The pointer, for hover highlights (the app passes every move).
	void setMouse(glm::vec2 pos) { m_mouse = pos; }
	/// Right edge of the last button, after the last draw.
	float contentRight() const { return m_right; }

	enum class Icon { New, Open, Save, Undo, Redo, Play, Pause, Stop, Next, Add, Duplicate, Delete, Bake, Unbake, Export };

private:
	struct Button {
		std::string command, label;
		Icon icon;
		bool groupStart = false;
		Box box;
	};

	bool enabled(const Button& b);
	int hit(glm::vec2 pos) const;

	std::vector<Button> m_buttons;
	glm::vec2 m_mouse{ -1.f };
	int m_pressed = -1;
	float m_right = 0.f;
};

/// Draws a toolbar icon in a 16 x 16 box with its top-left corner at `at`.
void drawIcon(Painter& p, ToolbarView::Icon icon, glm::vec2 at, const glm::vec4& color, const glm::vec4& background);

} // namespace fx
