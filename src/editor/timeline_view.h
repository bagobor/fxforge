#pragma once

// The timeline: a ruler to scrub, a strip of the effect's stages, one row
// per track with its clip bar, fades, key ticks and event diamonds, and the
// playhead. Bars move and trim by dragging; events and stage starts move by
// dragging and are added by double-click.

#include "editor/view.h"

namespace fx {

class TimelineView : public View {
public:
	static constexpr float kHeaderWidth = 200.f;	///< track names; the curve view uses the same
	static constexpr float kRulerHeight = 22.f;
	static constexpr float kStageHeight = 20.f;	///< the stage strip under the ruler
	static constexpr float kRowHeight = 24.f;

	using View::View;

	void draw(Painter& p, const Box& area) override;
	void mouseDown(const MouseEvent& e) override;
	void mouseDrag(const MouseEvent& e) override;
	void mouseUp(const MouseEvent& e) override;
	void wheel(glm::vec2 pos, float delta, const Modifiers& mods) override;
	void menu(const std::string& id, int index) override;

private:
	enum class Drag { None, Scrub, Move, TrimStart, TrimEnd, Event, Stage, Pan, ScrollBar };
	static constexpr float kScrollBarWidth = 10.f;	///< the rows' scroll bar, at the right edge

	float contentX0() const { return m_area.x0 + kHeaderWidth; }
	float rowsTop() const { return m_area.y0 + kRulerHeight + kStageHeight; }
	float rowsHeight() const;	///< all the rows together
	float maxScroll() const;
	/// The scroll bar's thumb; empty when every row fits.
	Box scrollThumb() const;
	int rowAt(float y) const;	///< track index, -1 for none
	Box rowBox(int index) const;
	void drawRuler(Painter& p, const Box& r);
	void drawTrack(Painter& p, const Track& t, int index);
	void drawStages(Painter& p, const Box& r);
	void stageMouseDown(const MouseEvent& e, float t);
	Box groupsButton() const;	///< in the stage strip's header
	void showGroupMenu();

	Drag m_drag = Drag::None;
	uint32_t m_dragTrack = 0;
	int m_dragEvent = -1;
	float m_grabTime = 0.f;		///< time under the mouse at the press
	float m_origStart = 0.f, m_origEnd = 0.f, m_origEvent = 0.f;
	float m_grabX = 0.f, m_origT0 = 0.f;
	float m_scroll = 0.f;		///< rows scrolled, in pixels
	float m_grabY = 0.f, m_origScroll = 0.f;
	uint32_t m_menuTrack = 0;
	int m_dragStage = -1;
	std::vector<std::string> m_stageMenu;	///< the commands of the open stage menu
	int m_menuStage = -1;
	float m_menuTime = 0.f;
	/// The command and argument of each line of the open group menu.
	std::vector<std::pair<std::string, std::string>> m_groupMenu;
};

} // namespace fx
