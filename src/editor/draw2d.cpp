#include "editor/draw2d.h"

#include <guilib/guilib.h>

#include <algorithm>
#include <cmath>

namespace fx {

namespace {
gui::Rect toRect(const Box& b) { return gui::Rect(b.x0, b.y0, b.x1, b.y1); }
gui::Color toColor(const glm::vec4& c) { return gui::Color(c.r, c.g, c.b, c.a); }
}

void Painter::begin(gui::Renderer& r, const gui::Image* white, gui::Font* font, gui::Font* small, const Box& clip)
{
	m_r = &r;
	m_white = white;
	m_font = font;
	m_small = small ? small : font;
	m_clip.assign(1, clip);
}

void Painter::rect(const Box& b, const glm::vec4& color)
{
	if (!m_white || b.w() <= 0.f || b.h() <= 0.f)
		return;
	const Box c = clip();
	if (b.x1 <= c.x0 || b.x0 >= c.x1 || b.y1 <= c.y0 || b.y0 >= c.y1)
		return;
	m_r->draw(*m_white, toRect(b), 0.f, toRect(c), gui::ColorRect(toColor(color)));
}

void Painter::frame(const Box& b, const glm::vec4& color, float w)
{
	rect({ b.x0, b.y0, b.x1, b.y0 + w }, color);
	rect({ b.x0, b.y1 - w, b.x1, b.y1 }, color);
	rect({ b.x0, b.y0 + w, b.x0 + w, b.y1 - w }, color);
	rect({ b.x1 - w, b.y0 + w, b.x1, b.y1 - w }, color);
}

void Painter::line(glm::vec2 a, glm::vec2 b, const glm::vec4& color, float width)
{
	if (!m_white)
		return;
	// axis-aligned lines are plain rectangles: crisper than the line quads
	if (a.x == b.x) {
		rect({ a.x - width * 0.5f, std::min(a.y, b.y), a.x + width * 0.5f, std::max(a.y, b.y) }, color);
		return;
	}
	if (a.y == b.y) {
		rect({ std::min(a.x, b.x), a.y - width * 0.5f, std::max(a.x, b.x), a.y + width * 0.5f }, color);
		return;
	}
	gui::vec2 p[2] = { gui::vec2(a.x, a.y), gui::vec2(b.x, b.y) };
	m_r->drawLine(*m_white, p, 2, 0.f, toRect(clip()), toColor(color), width);
}

void Painter::polyline(const std::vector<glm::vec2>& pts, const glm::vec4& color, float width)
{
	if (!m_white || pts.size() < 2)
		return;
	// gamegui's Renderer::drawLine takes its points as separate pairs (and
	// reads past the end for more than two), so each segment goes on its own
	const gui::Rect c = toRect(clip());
	const gui::Color col = toColor(color);
	for (size_t i = 0; i + 1 < pts.size(); ++i) {
		gui::vec2 seg[2] = { gui::vec2(pts[i].x, pts[i].y), gui::vec2(pts[i + 1].x, pts[i + 1].y) };
		m_r->drawLine(*m_white, seg, 2, 0.f, c, col, width);
	}
}

void Painter::diamond(glm::vec2 c, float r, const glm::vec4& color)
{
	if (!m_white)
		return;
	// a segment as long as it is wide, along the diagonal
	const float h = r * 0.5f;
	gui::vec2 p[2] = { gui::vec2(c.x - h, c.y - h), gui::vec2(c.x + h, c.y + h) };
	m_r->drawLine(*m_white, p, 2, 0.f, toRect(clip()), toColor(color), r * 1.41421356f);
}

void Painter::triangle(glm::vec2 a, glm::vec2 b, glm::vec2 c, const glm::vec4& color)
{
	// gamegui's Renderer has no public triangle call, so fill the triangle
	// with thin horizontal spans (half a window unit: one pixel on 2x screens).
	if (a.y > b.y) std::swap(a, b);
	if (b.y > c.y) std::swap(b, c);
	if (a.y > b.y) std::swap(a, b);
	auto xAt = [](glm::vec2 p, glm::vec2 q, float y) {
		return q.y == p.y ? p.x : p.x + (q.x - p.x) * (y - p.y) / (q.y - p.y);
	};
	const float step = 0.5f;
	for (float y = a.y; y < c.y; y += step) {
		const float y1 = std::min(y + step, c.y);
		const float ym = (y + y1) * 0.5f;
		float x0 = xAt(a, c, ym);
		float x1 = ym < b.y ? xAt(a, b, ym) : xAt(b, c, ym);
		if (x0 > x1) std::swap(x0, x1);
		rect({ x0, y, x1, y1 }, color);
	}
}

void Painter::text(const Box& b, const std::string& s, const glm::vec4& color, Align align, bool small)
{
	gui::Font* f = small ? m_small : m_font;
	if (!f || s.empty())
		return;
	const float fh = f->getFontHeight();
	const float y = std::floor(b.y0 + (b.h() - fh) * 0.5f);
	gui::TextFormatting fmt = align == Align::Left ? gui::LeftAligned : align == Align::Center ? gui::Centred : gui::RightAligned;
	const Box c = clip().intersect(b.inset(-1.f));
	if (c.w() <= 0.f || c.h() <= 0.f)
		return;
	f->drawText(s, gui::Rect(b.x0, y, b.x1, y + fh + 2.f), 0.f, toRect(c), fmt, gui::ColorRect(toColor(color)), 1.f, 1.f);
}

float Painter::textWidth(const std::string& s, bool small) const
{
	gui::Font* f = small ? m_small : m_font;
	return f ? f->getTextExtent(s) : 0.f;
}

void Painter::pushClip(const Box& b) { m_clip.push_back(clip().intersect(b)); }

void Painter::popClip()
{
	if (m_clip.size() > 1)
		m_clip.pop_back();
}

glm::vec4 trackColor(int type)
{
	switch (type) {
	case 0: return { 0.95f, 0.55f, 0.2f, 1.f };	// particles
	case 1: return { 0.85f, 0.4f, 0.75f, 1.f };	// baked
	case 2: return { 0.35f, 0.7f, 0.95f, 1.f };	// mesh
	case 3: return { 0.4f, 0.85f, 0.5f, 1.f };	// sound
	case 5: return { 0.45f, 0.75f, 1.f, 1.f };	// force
	case 6: return { 0.6f, 0.9f, 0.65f, 1.f };	// collider
	default: return { 0.92f, 0.85f, 0.35f, 1.f };	// events
	}
}

} // namespace fx
