#include "editor/draw2d.h"

#include <guilib/guilib.h>

#include <algorithm>
#include <cmath>

namespace fx {

namespace {
gui::Rect toRect(const Box& b) { return gui::Rect(b.x0, b.y0, b.x1, b.y1); }
gui::Color toColor(const glm::vec4& c) { return gui::Color(c.r, c.g, c.b, c.a); }

// the cells of data/imageset/shapes_field.png (tools/draw_shape_masks.py)
constexpr float kCell = 72.f;		// texels, margin included
constexpr float kSpread = 12.f;		// the margin: how far the distances reach
constexpr float kCircleX = 0.f, kDiamondX = 72.f, kIconsX = 144.f;
}

// ---- shapes -------------------------------------------------------------------

ShapeImages::ShapeImages(gui::Imageset& set, size_t fieldTexture, float atlasWidth)
	: m_set(set), m_texture(fieldTexture)
{
	m_circle = define("shape.circle", kCircleX, 32.f, 0.f);
	m_diamond = define("shape.diamond", kDiamondX, 32.f, 0.f);
	// an older atlas may stop short: those icons fall back to their strokes
	for (size_t i = 0; i < size_t(ShapeIcon::Count); ++i) {
		const float x = kIconsX + kCell * float(i);
		if (x + kCell <= atlasWidth)
			m_icons[i] = define("shape.icon." + std::to_string(i), x, 16.f, 0.f);
	}
}

const gui::Image* ShapeImages::define(const std::string& name, float cellX, float size, float slice)
{
	gui::SubImage sub{};
	sub.m_ordinal = m_texture;
	sub.m_src = gui::Rect(cellX, 0.f, cellX + kCell, kCell);
	sub.m_crop = gui::Rect(0.f, 0.f, 0.f, 0.f);
	sub.m_offset = gui::point(0.f, 0.f);
	sub.m_fieldSpread = kSpread;
	sub.m_fieldBox = gui::Rect(0.f, 0.f, size, size);
	if (slice > 0.f) {
		// each corner is a quarter of the shape, drawn `slice` units across
		const float half = 0.5f * (kCell - 2.f * kSpread);
		sub.m_slice = gui::Rect(slice, slice, slice, slice);
		sub.m_sliceTexels = gui::Rect(half, half, half, half);
	}
	gui::Image::SubImages subs{ sub };
	m_set.DefineImage(name, gui::Size(size, size), subs);
	return m_set.GetImage(name);
}

const gui::Image* ShapeImages::rounded(float radius)
{
	const int key = int(std::lround(radius * 4.f));
	if (key <= 0)
		return nullptr;
	auto it = m_rounded.find(key);
	if (it != m_rounded.end())
		return it->second;
	const float r = float(key) * 0.25f;
	const gui::Image* img = define("shape.rounded." + std::to_string(key), kCircleX, 2.f * r, r);
	m_rounded[key] = img;
	return img;
}

// ---- painter ------------------------------------------------------------------

namespace {
// whether b shows through the clip c: an empty (or inverted) clip shows nothing
bool overlaps(const Box& b, const Box& c)
{
	return c.w() > 0.f && c.h() > 0.f && b.x1 > c.x0 && b.x0 < c.x1 && b.y1 > c.y0 && b.y0 < c.y1;
}
}

void Painter::begin(gui::Renderer& r, const gui::Image* white, ShapeImages* shapes, gui::Font* font, gui::Font* small,
	const Box& clip)
{
	m_r = &r;
	m_white = white;
	m_shapes = shapes;
	m_font = font;
	m_small = small ? small : font;
	m_clip.assign(1, clip);
}

void Painter::rect(const Box& b, const glm::vec4& color)
{
	if (!m_white || b.w() <= 0.f || b.h() <= 0.f)
		return;
	const Box c = clip();
	if (!overlaps(b, c))
		return;
	m_r->draw(*m_white, toRect(b), 0.f, toRect(c), gui::ColorRect(toColor(color)));
}

void Painter::field(const gui::Image* img, const Box& b, const glm::vec4& color)
{
	if (b.w() <= 0.f || b.h() <= 0.f)
		return;
	const Box c = clip();
	if (!overlaps(b, c))
		return;
	m_r->draw(*img, toRect(b), 0.f, toRect(c), gui::ColorRect(toColor(color)));
}

void Painter::roundRect(const Box& b, const glm::vec4& color, float radius)
{
	const gui::Image* img = m_shapes ? m_shapes->rounded(radius) : nullptr;
	if (!img) {
		rect(b, color);
		return;
	}
	field(img, b, color);
}

void Painter::roundRect(const Box& b, const glm::vec4& fill, float radius, const glm::vec4& border, float borderWidth)
{
	// the border is the whole shape under a smaller one: the corners stay concentric
	roundRect(b, border, radius);
	roundRect(b.inset(borderWidth), fill, std::max(radius - borderWidth, 0.f));
}

void Painter::circle(glm::vec2 c, float r, const glm::vec4& color)
{
	if (r <= 0.f)
		return;
	if (!m_shapes) {
		rect({ c.x - r, c.y - r, c.x + r, c.y + r }, color);	// no atlas: a square will do
		return;
	}
	field(m_shapes->circle(), { c.x - r, c.y - r, c.x + r, c.y + r }, color);
}

void Painter::circle(glm::vec2 c, float r, const glm::vec4& fill, const glm::vec4& border, float borderWidth)
{
	circle(c, r, border);
	circle(c, r - borderWidth, fill);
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
	// gamegui's line quads do not honour the clip rectangle: cut the segment
	// to it here (Liang-Barsky), so a line ends where its clip does. The box
	// shrinks by how far the line's width reaches across each axis, so the
	// quad's corners stay inside the clip too.
	const glm::vec2 d = b - a;
	const float len = glm::length(d);
	const glm::vec2 reach = len > 0.f ? glm::abs(glm::vec2(d.y, d.x)) / len * (0.5f * width) : glm::vec2(0.f);
	const Box c{ clip().x0 + reach.x, clip().y0 + reach.y, clip().x1 - reach.x, clip().y1 - reach.y };
	float t0 = 0.f, t1 = 1.f;
	const float pp[4] = { -d.x, d.x, -d.y, d.y };
	const float qq[4] = { a.x - c.x0, c.x1 - a.x, a.y - c.y0, c.y1 - a.y };
	for (int i = 0; i < 4; ++i) {
		if (pp[i] == 0.f) {
			if (qq[i] < 0.f)
				return;
			continue;
		}
		const float r = qq[i] / pp[i];
		if (pp[i] < 0.f) t0 = std::max(t0, r);
		else t1 = std::min(t1, r);
		if (t0 > t1)
			return;
	}
	const glm::vec2 s = a + d * t0, e = a + d * t1;
	gui::vec2 p[2] = { gui::vec2(s.x, s.y), gui::vec2(e.x, e.y) };
	m_r->drawLine(*m_white, p, 2, 0.f, toRect(clip()), toColor(color), width);
}

void Painter::polyline(const std::vector<glm::vec2>& pts, const glm::vec4& color, float width)
{
	// gamegui's Renderer::drawLine takes its points as separate pairs (and
	// reads past the end for more than two), so each segment goes on its own,
	// through line() so it is clipped
	for (size_t i = 0; i + 1 < pts.size(); ++i)
		line(pts[i], pts[i + 1], color, width);
}

void Painter::diamond(glm::vec2 c, float r, const glm::vec4& color)
{
	if (m_shapes) {
		field(m_shapes->diamond(), { c.x - r, c.y - r, c.x + r, c.y + r }, color);
		return;
	}
	if (!m_white)
		return;
	// a segment as long as it is wide, along the diagonal
	const float h = r * 0.5f;
	gui::vec2 p[2] = { gui::vec2(c.x - h, c.y - h), gui::vec2(c.x + h, c.y + h) };
	m_r->drawLine(*m_white, p, 2, 0.f, toRect(clip()), toColor(color), r * 1.41421356f);
}

bool Painter::icon(ShapeIcon i, const Box& b, const glm::vec4& color)
{
	const gui::Image* img = m_shapes ? m_shapes->icon(i) : nullptr;
	if (!img)
		return false;
	field(img, b, color);
	return true;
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

void Painter::text(const Box& b, const std::string& s, const glm::vec4& color, Align align, bool small, bool shadow)
{
	gui::Font* f = small ? m_small : m_font;
	if (!f || s.empty())
		return;
	const float fh = f->getFontHeight();
	const float y = std::floor(b.y0 + (b.h() - fh) * 0.5f);
	gui::TextFormatting fmt = align == Align::Left ? gui::LeftAligned : align == Align::Center ? gui::Centred : gui::RightAligned;
	const Box c = clip().intersect(b.inset(shadow ? -4.f : -1.f));
	if (c.w() <= 0.f || c.h() <= 0.f)
		return;
	gui::TextEffects fx;
	if (shadow) {
		fx.shadowColor = gui::Color(0.f, 0.f, 0.f, 0.9f * color.a);
		fx.shadowOffset = gui::point(0.f, 1.f);
		fx.shadowSoftness = 1.5f;
	}
	f->drawText(s, gui::Rect(b.x0, y, b.x1, y + fh + 2.f), 0.f, toRect(c), fmt, gui::ColorRect(toColor(color)), 1.f, 1.f,
		shadow ? &fx : nullptr);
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
	case 8: return { 0.95f, 0.45f, 0.45f, 1.f };	// ribbon
	default: return { 0.92f, 0.85f, 0.35f, 1.f };	// events, decals, lights
	}
}

} // namespace fx
