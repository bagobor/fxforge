#pragma once

// The curve editor for the property selected in the inspector: one line per
// component, keys you drag in time and value, a key added by double-click,
// interpolation and delete from a key's context menu. Curves over track time
// line up with the timeline; curves over particle age span 0..1, and a
// click in the ruler moves the age the inspector shows.

#include "editor/view.h"

namespace fx {

class CurveView : public View {
public:
	using View::View;

	void draw(Painter& p, const Box& area) override;
	void mouseDown(const MouseEvent& e) override;
	void mouseDrag(const MouseEvent& e) override;
	void mouseUp(const MouseEvent& e) override;
	void wheel(glm::vec2 pos, float delta, const Modifiers& mods) override;
	void menu(const std::string& id, int index) override;

private:
	enum class Drag { None, Key, Ruler, Pan };

	struct Frame {	// this frame's mapping
		Box plot;
		float u0 = 0.f, u1 = 1.f;	///< curve time at plot.x0 / x1
		float v0 = 0.f, v1 = 1.f;	///< value at plot.y1 / y0
		float trackStart = 0.f;
		bool normalized = false;
	};

	float xOf(float u) const;
	float uOf(float x) const;
	float yOf(float v) const;
	float vOf(float y) const;
	void fit(const Property& p);
	/// The key and component under a point, or false.
	bool hitKey(const Property& p, glm::vec2 pos, int& key, int& component) const;

	Frame m_f;
	std::string m_fitFor;	///< property the value range was fitted to
	float m_v0 = 0.f, m_v1 = 1.f;
	bool m_frozen = false;	///< no refit while dragging
	bool m_userZoom = false;	///< the wheel zoomed: keep the view until the property changes
	Drag m_drag = Drag::None;
	int m_dragComponent = 0;
	float m_grabX = 0.f, m_origT0 = 0.f;
	int m_menuKey = -1;
};

} // namespace fx
