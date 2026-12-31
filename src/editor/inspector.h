#pragma once

// The inspector: the selected track's properties (or the effect's when no
// track is selected), grouped in sections.
//
//  - numbers: drag sideways to change (shift: finer, cmd/ctrl: coarser),
//    click to type a value, Enter to apply, Esc to cancel
//  - animatable values have a key diamond: click to key / unkey the value at
//    the playhead (shift-click drops all keys); while a curve is animated,
//    changing the value keys it at the playhead
//  - click a property's label to show its curve in the curve view
//  - enums and file names open a menu of choices

#include "editor/text_edit.h"
#include "editor/view.h"

namespace fx {

class Inspector : public View {
public:
	static constexpr float kRow = 22.f;
	static constexpr float kLabelWidth = 128.f;

	using View::View;

	void draw(Painter& p, const Box& area) override;
	void mouseDown(const MouseEvent& e) override;
	void mouseDrag(const MouseEvent& e) override;
	void mouseUp(const MouseEvent& e) override;
	void wheel(glm::vec2 pos, float delta, const Modifiers& mods) override;
	/// True once after a tap (no drag) on an animated property's name: the
	/// app shows that curve.
	bool takeCurvePick() { const bool r = m_curvePicked; m_curvePicked = false; return r; }
	void menu(const std::string& id, int index) override;

	bool wantsKeyboard() const override { return m_edit.active; }
	bool key(int glfwKey, const Modifiers& mods) override;
	bool character(unsigned codepoint) override;

	/// Applies an inline edit in progress (when the selection changes).
	void commitEdit();

private:
	enum class What { Label, Field, Key, Check, Dropdown, EffectButton, AddEvent, AddParameter };
	struct Hit {
		Box box;
		What what;
		std::string prop;
		int component = 0;
	};
	struct Edit {
		bool active = false;
		std::string prop;
		int component = 0;
		TextEdit field;
		uint32_t track = 0;
		// where the text was drawn last, for the mouse: the x of its start
		// and of every place the caret can stand
		float originX = 0.f;
		float scroll = 0.f;
		std::vector<std::pair<size_t, float>> stops;
		bool selecting = false;	///< the mouse is dragging a selection
	};

	const Property* find(const std::string& id) const;
	void drawRow(Painter& p, const Property& prop, const Box& row);
	void drawField(Painter& p, const Box& b, const Property& prop, int component, const std::string& text, bool editable);
	void drawKeyButton(Painter& p, const Box& b, const Property& prop);
	std::string valueText(const Property& prop, int component) const;
	float time(const Property& prop);
	void startEdit(const Property& prop, int component);
	size_t caretAt(float x) const;

	std::vector<Hit> m_hits;
	float m_scroll = 0.f;
	float m_contentHeight = 0.f;
	Edit m_edit;

	// dragging a number
	// A drag mostly up or down scrolls the list (touch screens have no
	// wheel): from a name or an empty spot at once, from a number once the
	// drag turns out vertical rather than a horizontal scrub.
	bool m_panArmed = false;
	bool m_panning = false;
	glm::vec2 m_pressPos{ 0.f };
	float m_pressScroll = 0.f;
	bool m_labelPress = false;	///< the press was on an animated property's name
	bool m_curvePicked = false;
	bool m_dragging = false;
	bool m_moved = false;
	std::string m_dragProp;
	int m_dragComponent = 0;
	float m_dragStartX = 0.f;
	float m_dragStartValue = 0.f;

	std::string m_menuProp;
	/// What the lines of a row's menu do to the parameters: link or unlink
	/// the row (-1 links it to a new one), or delete one.
	struct ParameterChoice {
		enum { Link, Unlink, Delete } what;
		int parameter;
	};
	std::vector<ParameterChoice> m_parameterChoices;
	void showRowMenu(const Property& prop);
	void changeParameter(const ParameterChoice& choice, const std::string& property);
	std::vector<std::string> m_menuChoices;
	bool m_menuBrowse = false;	///< the menu's last line opens the system's file dialog
};

} // namespace fx
