#include "editor/toolbar_view.h"

#include <cmath>

namespace fx {

namespace {
	constexpr float kIcon = 16.f;
	constexpr float kHeight = 26.f;
	constexpr float kPadX = 8.f;
	constexpr float kGap = 6.f;		///< icon to label
	constexpr float kGroupGap = 10.f;
	constexpr float kMargin = 8.f;		///< left and right of the buttons
	constexpr float kRowHeight = 36.f;	///< one compact row, as tall as the labelled bar
	/// A compact button: the icon and its padding.
	constexpr float kIconButton = kPadX + kIcon + kPadX + 2.f;

	const glm::vec4 kGroupBg{ 0.145f, 0.152f, 0.172f, 1.f };
	const glm::vec4 kHover{ 0.235f, 0.245f, 0.28f, 1.f };
	const glm::vec4 kPressed{ 0.2f, 0.33f, 0.55f, 1.f };
}

ToolbarView::ToolbarView(EditorServices& app) : View(app)
{
	auto add = [this](const char* cmd, const char* label, Icon icon, bool group = false) {
		m_buttons.push_back({ cmd, label, icon, group, {} });
	};
	add("new", "New", Icon::New, true);
	add("open", "Open", Icon::Open);
	add("save", "Save", Icon::Save);
	add("save-as", "Save as", Icon::Save);
	add("undo", "Undo", Icon::Undo, true);
	add("redo", "Redo", Icon::Redo);
	add("play", "Play", Icon::Play, true);
	add("stop", "Stop", Icon::Stop);
	add("next-stage", "Next stage", Icon::Next);
	add("add", "Track", Icon::Add, true);
	add("duplicate", "Duplicate", Icon::Duplicate);
	add("delete", "Delete", Icon::Delete);
	add("bake", "Bake", Icon::Bake, true);
	add("unbake", "Unbake", Icon::Unbake);
#ifndef FXFORGE_NO_VULKAN
	// the browser has no folder to export into
	add("export-godot", "Godot", Icon::Export, true);
#endif
}

int ToolbarView::placeCompact(const Box& area, float rowHeight)
{
	const float right = area.x1 - kMargin;
	float x = area.x0 + kMargin;
	int row = 0;
	for (size_t i = 0; i < m_buttons.size(); ++i) {
		if (m_buttons[i].groupStart && i > 0) {
			// the group's width, to move it to the next row whole
			size_t end = i + 1;
			while (end < m_buttons.size() && !m_buttons[end].groupStart) ++end;
			const float groupW = float(end - i) * kIconButton;
			x += kGroupGap;
			if (x + groupW > right) {
				++row;
				x = area.x0 + kMargin;
			}
		}
		const float y0 = area.y0 + float(row) * rowHeight + std::floor((rowHeight - kHeight) * 0.5f);
		m_buttons[i].box = { x, y0, x + kIconButton, y0 + kHeight };
		x += kIconButton;
	}
	return row + 1;
}

int ToolbarView::rows(float width) const
{
	if (!m_compact)
		return 1;
	// a copy, so asking moves no button
	ToolbarView copy = *this;
	return copy.placeCompact({ 0.f, 0.f, width, kRowHeight }, kRowHeight);
}

bool ToolbarView::enabled(const Button& b)
{
	Document& doc = m_app.doc();
	const Track* t = doc.track();
	if (b.command == "undo") return doc.canUndo();
	if (b.command == "redo") return doc.canRedo();
	if (b.command == "duplicate" || b.command == "delete") return t != nullptr;
	if (b.command == "bake") return t && (t->type() == TrackType::Particles || t->type() == TrackType::BakedParticles);
	if (b.command == "unbake") return t && t->type() == TrackType::BakedParticles;
	if (b.command == "next-stage") return doc.effect.stageAt(m_app.time()) + 1 < int(doc.effect.stages.size());
	return true;
}

int ToolbarView::hit(glm::vec2 pos) const
{
	for (size_t i = 0; i < m_buttons.size(); ++i)
		if (m_buttons[i].box.contains(pos)) return int(i);
	return -1;
}

void ToolbarView::draw(Painter& p, const Box& area)
{
	m_area = area;
	// labelled, when the row fits; icons alone otherwise (all of them still
	// in one row unless compact: a window too wide for the compact layout fits them)
	m_iconsOnly = m_compact;
	if (!m_compact) {
		const float y0 = area.y0 + std::floor((area.h() - kHeight) * 0.5f);
		float x = area.x0 + kMargin;
		for (size_t i = 0; i < m_buttons.size(); ++i) {
			Button& b = m_buttons[i];
			if (b.groupStart && i > 0) x += kGroupGap;
			const std::string& label = b.command == "play" && m_app.playing() ? std::string("Pause") : b.label;
			const float w = std::ceil(kPadX + kIcon + kGap + p.textWidth(label) + kPadX + 2.f);
			b.box = { x, y0, x + w, y0 + kHeight };
			x += w;
		}
		m_iconsOnly = x > area.x1 - kMargin;
	}
	const int rows = m_iconsOnly ? placeCompact(area, m_compact ? kRowHeight : area.h()) : 1;
	m_right = m_buttons.back().box.x1;
	const float rowH = m_compact ? kRowHeight : area.h();
	const float rowY0 = area.y0 + float(rows - 1) * rowH;
	m_spare = { m_right, rowY0, area.x1, rowY0 + rowH };

	// one group background behind each run of buttons
	std::vector<Box> groups;
	for (size_t i = 0; i < m_buttons.size(); ++i) {
		const Button& b = m_buttons[i];
		if (b.groupStart || groups.empty()) groups.push_back(b.box);
		else groups.back().x1 = b.box.x1;
	}

	for (const Box& g : groups) {
		p.roundRect(g, kGroupBg, theme::radius + 1.f, theme::border);
	}
	const int hover = hit(m_mouse);
	for (size_t i = 0; i < m_buttons.size(); ++i) {
		const Button& b = m_buttons[i];
		const bool on = enabled(b);
		glm::vec4 bg = kGroupBg;
		if (on && m_pressed == int(i) && hover == int(i)) bg = kPressed;
		else if (on && (hover == int(i) || m_pressed == int(i))) bg = kHover;
		if (bg != kGroupBg) p.roundRect(b.box.inset(2.f), bg, theme::radius);
		// thin dividers between buttons of a group
		if (!b.groupStart && i > 0)
			p.line({ b.box.x0, b.box.y0 + 5.f }, { b.box.x0, b.box.y1 - 5.f }, theme::border);

		const bool playing = b.command == "play" && m_app.playing();
		const glm::vec4 fg = !on ? theme::withAlpha(theme::dim, 0.45f) : playing ? theme::accent : theme::text;
		const glm::vec4 iconColor = !on ? fg : playing ? theme::accent : glm::vec4(0.78f, 0.8f, 0.86f, 1.f);
		const glm::vec2 at{ b.box.x0 + kPadX, b.box.y0 + (kHeight - kIcon) * 0.5f };
		drawIcon(p, playing ? Icon::Pause : b.icon, at, iconColor, bg);
		if (!m_iconsOnly)
			p.text({ at.x + kIcon + kGap, b.box.y0, b.box.x1, b.box.y1 }, playing ? "Pause" : b.label, fg);
	}
}

void ToolbarView::mouseDown(const MouseEvent& e)
{
	m_mouse = e.pos;
	const int i = hit(e.pos);
	m_pressed = e.button == 0 && i >= 0 && enabled(m_buttons[size_t(i)]) ? i : -1;
}

void ToolbarView::mouseUp(const MouseEvent& e)
{
	m_mouse = e.pos;
	const int i = m_pressed;
	m_pressed = -1;
	if (i >= 0 && hit(e.pos) == i && enabled(m_buttons[size_t(i)]))
		m_app.command(m_buttons[size_t(i)].command);
}

// ---------------------------------------------------------------------------
// icons: distance field shapes, or strokes and fills on a 16 x 16 grid
// ---------------------------------------------------------------------------

static_assert(int(ShapeIcon::Unbake) == int(ToolbarView::Icon::Unbake), "ShapeIcon starts with the toolbar's icons");

void drawIcon(Painter& p, ToolbarView::Icon icon, glm::vec2 at, const glm::vec4& c, const glm::vec4& bg)
{
	// from the distance field atlas when it is loaded; the strokes below are
	// the fallback (and what tools/draw_shape_masks.py draws)
	if (p.icon(ShapeIcon(int(icon)), { at.x, at.y, at.x + 16.f, at.y + 16.f }, c))
		return;
	using I = ToolbarView::Icon;
	const float w = 1.5f;
	auto P = [&](float x, float y) { return at + glm::vec2(x, y); };
	auto path = [&](std::initializer_list<glm::vec2> pts, float width = 1.5f) { p.polyline(pts, c, width); };
	auto box = [&](float x0, float y0, float x1, float y1) { return Box{ at.x + x0, at.y + y0, at.x + x1, at.y + y1 }; };
	// a curved arrow: left to right along the top, round the right side,
	// back along the bottom; mirrored for redo
	auto turnArrow = [&](bool mirror) {
		auto X = [&](float x) { return mirror ? 16.f - x : x; };
		std::vector<glm::vec2> pts{ P(X(5.f), 4.5f) };
		for (int k = 0; k <= 12; ++k) {
			const float a = -1.5707963f + 3.1415927f * float(k) / 12.f;
			pts.push_back(P(X(9.5f + 4.f * std::cos(a)), 8.5f + 4.f * std::sin(a)));
		}
		pts.push_back(P(X(5.f), 12.5f));
		p.polyline(pts, c, w);
		p.triangle(P(X(1.f), 4.5f), P(X(5.5f), 1.f), P(X(5.5f), 8.f), c);
	};

	switch (icon) {
	case I::New:
		path({ P(3.5f, 1.5f), P(10.f, 1.5f), P(13.5f, 5.f), P(13.5f, 14.5f), P(3.5f, 14.5f), P(3.5f, 1.5f) });
		path({ P(10.f, 1.5f), P(10.f, 5.f), P(13.5f, 5.f) });
		break;
	case I::Open:
		path({ P(1.5f, 3.f), P(6.f, 3.f), P(7.5f, 4.5f), P(14.5f, 4.5f), P(14.5f, 13.5f), P(1.5f, 13.5f), P(1.5f, 3.f) });
		p.line(P(1.5f, 7.f), P(14.5f, 7.f), c, w);
		break;
	case I::Save:
		path({ P(2.f, 2.f), P(11.5f, 2.f), P(14.f, 4.5f), P(14.f, 14.f), P(2.f, 14.f), P(2.f, 2.f) });
		p.rect(box(5.f, 2.f, 10.5f, 6.f), c);
		p.frame(box(4.5f, 9.f, 11.5f, 14.f), c, w);
		break;
	case I::Undo: turnArrow(false); break;
	case I::Redo: turnArrow(true); break;
	case I::Play:
		p.triangle(P(4.f, 2.f), P(14.f, 8.f), P(4.f, 14.f), c);
		break;
	case I::Pause:
		p.roundRect(box(3.5f, 2.f, 6.5f, 14.f), c, 1.f);
		p.roundRect(box(9.5f, 2.f, 12.5f, 14.f), c, 1.f);
		break;
	case I::Stop:
		p.roundRect(box(3.f, 3.f, 13.f, 13.f), c, 1.5f);
		break;
	case I::Next:	// skip forward: a triangle up to a bar
		p.triangle(P(2.5f, 2.5f), P(11.f, 8.f), P(2.5f, 13.5f), c);
		p.rect(box(11.5f, 2.5f, 14.f, 13.5f), c);
		break;
	case I::Add:
		p.line(P(8.f, 2.f), P(8.f, 14.f), c, 2.f);
		p.line(P(2.f, 8.f), P(14.f, 8.f), c, 2.f);
		break;
	case I::Duplicate:
		p.frame(box(1.5f, 1.5f, 10.5f, 10.5f), c, w);
		p.rect(box(5.5f, 5.5f, 14.5f, 14.5f), bg);
		p.frame(box(5.5f, 5.5f, 14.5f, 14.5f), c, w);
		break;
	case I::Delete:
		p.line(P(1.5f, 4.f), P(14.5f, 4.f), c, w);
		path({ P(6.f, 4.f), P(6.f, 1.5f), P(10.f, 1.5f), P(10.f, 4.f) });
		path({ P(3.5f, 4.f), P(4.5f, 14.5f), P(11.5f, 14.5f), P(12.5f, 4.f) });
		p.line(P(6.75f, 7.f), P(6.75f, 12.f), c, 1.f);
		p.line(P(9.25f, 7.f), P(9.25f, 12.f), c, 1.f);
		break;
	case I::Bake:
		p.line(P(8.f, 1.f), P(8.f, 7.5f), c, w);
		p.triangle(P(4.f, 6.5f), P(12.f, 6.5f), P(8.f, 11.f), c);
		path({ P(2.f, 9.5f), P(2.f, 14.f), P(14.f, 14.f), P(14.f, 9.5f) });
		break;
	case I::Unbake:
		p.line(P(8.f, 5.f), P(8.f, 11.5f), c, w);
		p.triangle(P(4.f, 5.5f), P(12.f, 5.5f), P(8.f, 1.f), c);
		path({ P(2.f, 9.5f), P(2.f, 14.f), P(14.f, 14.f), P(14.f, 9.5f) });
		break;
	case I::Export:	// out of a box, to the right
		path({ P(8.5f, 2.5f), P(2.5f, 2.5f), P(2.5f, 13.5f), P(8.5f, 13.5f) });
		p.line(P(6.f, 8.f), P(11.f, 8.f), c, w);
		p.triangle(P(10.5f, 4.5f), P(15.f, 8.f), P(10.5f, 11.5f), c);
		break;
	}
}

} // namespace fx
