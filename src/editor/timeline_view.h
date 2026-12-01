#pragma once

// The timeline: a ruler to scrub, one row per track with its clip bar,
// fades, key ticks and event diamonds, and the playhead. Bars move and trim
// by dragging; events move by dragging and are added by double-click.

#include "editor/view.h"

namespace fx {

class TimelineView : public View {
public:
	static constexpr float kHeaderWidth = 200.f;	///< track names; the curve view uses the same
	static constexpr float kRulerHeight = 22.f;
	static constexpr float kRowHeight = 24.f;

	using View::View;

	void draw(Painter& p, const Box& area) override;
	void mouseDown(const MouseEvent& e) override;
	void mouseDrag(const MouseEvent& e) override;
	void mouseUp(const MouseEvent& e) override;
	void wheel(glm::vec2 pos, float delta, const Modifiers& mods) override;
	void menu(const std::string& id, int index) override;

private:
	enum class Drag { None, Scrub, Move, TrimStart, TrimEnd, Event, Pan };

	float contentX0() const { return m_area.x0 + kHeaderWidth; }
	int rowAt(float y) const;	///< track index, -1 for none
	Box rowBox(int index) const;
	void drawRuler(Painter& p, const Box& r);
	void drawTrack(Painter& p, const Track& t, int index);

	Drag m_drag = Drag::None;
	uint32_t m_dragTrack = 0;
	int m_dragEvent = -1;
	float m_grabTime = 0.f;		///< time under the mouse at the press
	float m_origStart = 0.f, m_origEnd = 0.f, m_origEvent = 0.f;
	float m_grabX = 0.f, m_origT0 = 0.f;
	float m_scroll = 0.f;		///< rows scrolled, in pixels
	uint32_t m_menuTrack = 0;
};

} // namespace fx
