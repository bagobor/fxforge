#include "editor/curve_view.h"

#include "editor/timeline_view.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace fx {

namespace {

constexpr float kRuler = 22.f;
constexpr float kStrip = 14.f;	///< colour gradient under colour curves

glm::vec4 componentColor(const Property& p, int c)
{
	static const glm::vec4 xyz[] = { { 0.95f, 0.36f, 0.36f, 1.f }, { 0.45f, 0.88f, 0.42f, 1.f },
		{ 0.4f, 0.62f, 1.f, 1.f }, { 0.85f, 0.85f, 0.85f, 1.f } };
	(void)p;
	return xyz[std::clamp(c, 0, 3)];
}

const char* componentName(const Property& p, int c)
{
	static const char* xyz[] = { "x", "y", "z" };
	static const char* rgba[] = { "r", "g", "b", "a" };
	if (components(p) == 1) return "value";
	return p.isColor ? rgba[c] : xyz[c];
}

} // namespace

float CurveView::xOf(float u) const { return m_f.plot.x0 + (u - m_f.u0) / (m_f.u1 - m_f.u0) * m_f.plot.w(); }
float CurveView::uOf(float x) const { return m_f.u0 + (x - m_f.plot.x0) / m_f.plot.w() * (m_f.u1 - m_f.u0); }
float CurveView::yOf(float v) const { return m_f.plot.y1 - (v - m_f.v0) / (m_f.v1 - m_f.v0) * m_f.plot.h(); }
float CurveView::vOf(float y) const { return m_f.v0 + (m_f.plot.y1 - y) / m_f.plot.h() * (m_f.v1 - m_f.v0); }

void CurveView::fit(const Property& p)
{
	float lo = 1e30f, hi = -1e30f;
	const int n = components(p);
	auto take = [&](const glm::vec4& v) {
		for (int c = 0; c < n; ++c) {
			lo = std::min(lo, v[c]);
			hi = std::max(hi, v[c]);
		}
	};
	const int samples = 64;
	for (int i = 0; i <= samples; ++i)
		take(getValue(p, m_f.u0 + (m_f.u1 - m_f.u0) * float(i) / samples));
	for (size_t k = 0; k < keyCount(p); ++k) {
		glm::vec4 v{ 0.f };
		for (int c = 0; c < n; ++c) v[c] = keyValue(p, k, c);
		take(v);
	}
	if (p.isColor) {
		lo = std::min(lo, 0.f);
		hi = std::max(hi, 1.f);
	}
	if (hi - lo < 1e-3f) {
		lo -= 0.5f;
		hi += 0.5f;
	}
	const float pad = (hi - lo) * 0.12f;
	m_v0 = lo - pad;
	m_v1 = hi + pad;
}

bool CurveView::hitKey(const Property& p, glm::vec2 pos, int& key, int& component) const
{
	const int n = components(p);
	float best = 7.f * 7.f;
	bool found = false;
	for (size_t k = 0; k < keyCount(p); ++k) {
		const float x = xOf(keyTime(p, k));
		for (int c = 0; c < n; ++c) {
			const glm::vec2 d = glm::vec2(x, yOf(keyValue(p, k, c))) - pos;
			const float dd = glm::dot(d, d);
			if (dd <= best) {
				best = dd;
				key = int(k);
				component = c;
				found = true;
			}
		}
	}
	return found;
}

void CurveView::draw(Painter& p, const Box& area)
{
	m_area = area;
	Document& doc = m_app.doc();
	p.rect(area, theme::panel);
	const float cx = area.x0 + TimelineView::kHeaderWidth;
	const Box ruler{ area.x0, area.y0, area.x1, area.y0 + kRuler };
	p.rect(ruler, theme::header);
	p.line({ cx, area.y0 }, { cx, area.y1 }, theme::border);

	const Property* prop = doc.prop();
	if (!prop || !isCurve(*prop)) {
		p.text({ area.x0 + 8.f, ruler.y0, cx, ruler.y1 }, "CURVES", theme::dim, Align::Left, true);
		p.text({ cx + 12.f, area.y0 + kRuler, area.x1, area.y1 },
			"Click the label of an animatable property in the inspector (the ones with a key diamond) to edit its curve here.",
			theme::dim);
		p.frame(area, theme::border);
		return;
	}

	const Track* track = doc.track();
	m_f.normalized = prop->normalized;
	m_f.trackStart = track ? track->start : 0.f;
	const bool strip = prop->isColor && components(*prop) == 4;
	m_f.plot = { cx + 10.f, area.y0 + kRuler + 8.f, area.x1 - 10.f, area.y1 - 8.f - (strip ? kStrip + 4.f : 0.f) };
	if (m_f.normalized) {
		m_f.u0 = 0.f;
		m_f.u1 = 1.f;
	} else {
		// the timeline's mapping, in track time
		const float tl = doc.view.toTime(m_f.plot.x0, cx) - m_f.trackStart;
		const float tr = doc.view.toTime(m_f.plot.x1, cx) - m_f.trackStart;
		m_f.u0 = tl;
		m_f.u1 = tr;
	}
	const std::string fitKey = prop->id + "#" + std::to_string(doc.sel.track);
	if (fitKey != m_fitFor) {
		m_userZoom = false;
		m_fitFor = fitKey;
	}
	if (!m_frozen && !m_userZoom)
		fit(*prop);
	m_f.v0 = m_v0;
	m_f.v1 = m_v1;

	// header: name and legend
	const int n = components(*prop);
	p.text({ area.x0 + 8.f, ruler.y0, cx - 8.f, ruler.y1 }, prop->label, theme::accent, Align::Left, false);
	{
		float lx = area.x0 + 8.f;
		const float ly = ruler.y1 + 4.f;
		for (int c = 0; c < n; ++c) {
			p.rect({ lx, ly + 5.f, lx + 10.f, ly + 9.f }, componentColor(*prop, c));
			p.text({ lx + 14.f, ly, lx + 60.f, ly + 14.f }, componentName(*prop, c), theme::text, Align::Left, true);
			lx += 46.f;
		}
		const char* domain = m_f.normalized ? "over particle age 0..1" : "over track time";
		p.text({ area.x0 + 8.f, ly + 16.f, cx - 8.f, ly + 30.f }, domain, theme::dim, Align::Left, true);
		if (!curveAnimated(*prop))
			p.text({ area.x0 + 8.f, ly + 32.f, cx - 8.f, ly + 46.f }, "constant: double-click to key", theme::dim, Align::Left, true);
		else
			p.text({ area.x0 + 8.f, ly + 32.f, cx - 8.f, ly + 46.f }, std::to_string(keyCount(*prop)) + " keys", theme::dim, Align::Left, true);
		if (m_f.normalized)
			p.text({ area.x0 + 8.f, ly + 48.f, cx - 8.f, ly + 62.f }, "click the ruler: age probe", theme::dim, Align::Left, true);
	}

	const Box plotArea{ cx + 1.f, area.y0 + kRuler, area.x1, area.y1 };
	p.pushClip(plotArea);

	// value grid
	const float vStep = tickStep(m_f.plot.h() / (m_f.v1 - m_f.v0), 28.f);
	for (float v = std::ceil(m_f.v0 / vStep) * vStep; v <= m_f.v1; v += vStep) {
		const float y = std::round(yOf(v));
		p.line({ plotArea.x0, y }, { plotArea.x1, y }, std::abs(v) < vStep * 0.01f ? theme::withAlpha(theme::text, 0.25f) : theme::withAlpha(theme::text, 0.07f));
		p.text({ plotArea.x0 + 3.f, y - 14.f, plotArea.x0 + 80.f, y }, formatNumber(v, 3), theme::dim, Align::Left, true);
	}
	// time grid
	const float uStep = tickStep(m_f.plot.w() / (m_f.u1 - m_f.u0), 60.f);
	for (float u = std::ceil(m_f.u0 / uStep) * uStep; u <= m_f.u1; u += uStep) {
		const float x = std::round(xOf(u));
		p.line({ x, plotArea.y0 }, { x, plotArea.y1 }, theme::withAlpha(theme::text, 0.07f));
	}
	p.popClip();

	// ruler labels and the marker: playhead or the age probe
	p.pushClip({ cx + 1.f, ruler.y0, area.x1, ruler.y1 });
	for (float u = std::ceil(m_f.u0 / uStep) * uStep; u <= m_f.u1; u += uStep) {
		const float x = std::round(xOf(u));
		p.line({ x, ruler.y1 - 6.f }, { x, ruler.y1 }, theme::dim);
		const float shown = m_f.normalized ? u : u + m_f.trackStart;
		p.text({ x + 3.f, ruler.y0, x + 60.f, ruler.y1 - 4.f }, formatNumber(shown, 2), theme::dim, Align::Left, true);
	}
	p.popClip();

	p.pushClip(plotArea);
	if (!m_f.normalized && track) {
		// outside the clip
		const float xs = xOf(0.f), xe = xOf(track->length());
		if (xs > plotArea.x0) p.rect({ plotArea.x0, plotArea.y0, xs, plotArea.y1 }, theme::withAlpha(theme::border, 0.5f));
		if (xe < plotArea.x1) p.rect({ xe, plotArea.y0, plotArea.x1, plotArea.y1 }, theme::withAlpha(theme::border, 0.5f));
	}

	// curves
	const float u0 = uOf(plotArea.x0), u1 = uOf(plotArea.x1);
	const int steps = std::max(8, int(plotArea.w() / 3.f));
	std::vector<glm::vec4> vals(size_t(steps) + 1);
	for (int i = 0; i <= steps; ++i)
		vals[size_t(i)] = getValue(*prop, u0 + (u1 - u0) * float(i) / float(steps));
	for (int c = 0; c < n; ++c) {
		std::vector<glm::vec2> pts;
		pts.reserve(vals.size());
		for (int i = 0; i <= steps; ++i)
			pts.push_back({ plotArea.x0 + plotArea.w() * float(i) / float(steps), yOf(vals[size_t(i)][c]) });
		p.polyline(pts, componentColor(*prop, c), 1.6f);
	}
	// keys
	for (size_t k = 0; k < keyCount(*prop); ++k) {
		const float x = xOf(keyTime(*prop, k));
		const bool sel = doc.sel.key == int(k);
		for (int c = 0; c < n; ++c) {
			const glm::vec2 kp{ x, yOf(keyValue(*prop, k, c)) };
			const float r = sel ? 5.f : 4.f;
			p.rect({ kp.x - r, kp.y - r, kp.x + r, kp.y + r }, sel ? theme::accent : theme::bg);
			p.frame({ kp.x - r, kp.y - r, kp.x + r, kp.y + r }, componentColor(*prop, c));
		}
		if (sel) {
			const char* names[] = { "step", "linear", "smooth" };
			p.text({ x + 8.f, plotArea.y0 + 2.f, x + 120.f, plotArea.y0 + 16.f },
				names[int(keyInterp(*prop, k))], theme::accent, Align::Left, true);
		}
	}
	// marker
	{
		const float u = m_f.normalized ? doc.normTime : m_app.time() - m_f.trackStart;
		const float x = xOf(u);
		p.line({ x, plotArea.y0 }, { x, plotArea.y1 }, m_f.normalized ? theme::key : theme::playhead, 1.5f);
	}
	p.popClip();

	// colour strip
	if (strip) {
		const Box s{ m_f.plot.x0, m_f.plot.y1 + 6.f, m_f.plot.x1, m_f.plot.y1 + 6.f + kStrip };
		p.pushClip(s);
		const int cells = std::max(4, int(s.w() / 4.f));
		for (int i = 0; i < cells; ++i) {
			const float a = float(i) / float(cells), b = float(i + 1) / float(cells);
			glm::vec4 c = getValue(*prop, uOf(s.x0 + s.w() * (a + b) * 0.5f));
			// over a checker so alpha shows
			const bool dark = (i / 2) % 2 == 0;
			const glm::vec3 under = dark ? glm::vec3(0.2f) : glm::vec3(0.35f);
			const glm::vec3 rgb = glm::min(glm::vec3(c), glm::vec3(1.f));
			const float al = std::clamp(c.a, 0.f, 1.f);
			p.rect({ s.x0 + s.w() * a, s.y0, s.x0 + s.w() * b + 0.5f, s.y1 }, glm::vec4(glm::mix(under, rgb, al), 1.f));
		}
		p.popClip();
		p.frame(s, theme::border);
	}
	p.frame(area, theme::border);
}

void CurveView::mouseDown(const MouseEvent& e)
{
	Document& doc = m_app.doc();
	const Property* prop = doc.prop();
	m_drag = Drag::None;
	if (!prop || !isCurve(*prop) || e.pos.x < m_area.x0 + TimelineView::kHeaderWidth)
		return;

	if (e.button == 2 || (e.button == 0 && e.mods.alt)) {
		if (!m_f.normalized) {
			m_drag = Drag::Pan;
			m_grabX = e.pos.x;
			m_origT0 = doc.view.t0;
		}
		return;
	}
	if (e.pos.y < m_area.y0 + kRuler) {
		if (e.button != 0) return;
		m_drag = Drag::Ruler;
		mouseDrag(e);
		return;
	}

	int key = -1, comp = 0;
	const bool hit = hitKey(*prop, e.pos, key, comp);
	if (e.button == 1) {
		if (hit) {
			doc.sel.key = key;
			m_menuKey = key;
			m_app.showMenu("curves.key", { "Step", "Linear", "Smooth", "Delete key" });
		} else {
			m_app.showMenu("curves.curve", { "Clear keys (keep value here)", "Fit view" });
		}
		return;
	}
	if (e.button != 0)
		return;
	if (hit) {
		doc.sel.key = key;
		m_dragComponent = comp;
		m_drag = Drag::Key;
		m_frozen = true;
		return;
	}
	if (e.doubleClick) {
		float u = uOf(e.pos.x);
		u = m_f.normalized ? std::clamp(std::round(u * 100.f) / 100.f, 0.f, 1.f) : snapTime(u);
		// key the component nearest the mouse at its value under the mouse
		const glm::vec4 here = getValue(*prop, u);
		const float v = vOf(e.pos.y);
		int best = 0;
		for (int c = 1; c < components(*prop); ++c)
			if (std::abs(here[c] - v) < std::abs(here[best] - v)) best = c;
		size_t k = addKey(*prop, u);
		k = moveKey(*prop, k, u, best, v);
		doc.sel.key = int(k);
		m_dragComponent = best;
		m_drag = Drag::Key;
		m_frozen = true;
		return;
	}
	doc.sel.key = -1;
}

void CurveView::mouseDrag(const MouseEvent& e)
{
	Document& doc = m_app.doc();
	const Property* prop = doc.prop();
	if (!prop)
		return;
	switch (m_drag) {
	case Drag::Pan:
		doc.view.t0 = m_origT0 - (e.pos.x - m_grabX) / doc.view.pxPerSec;
		break;
	case Drag::Ruler: {
		const float u = uOf(e.pos.x);
		if (m_f.normalized) doc.normTime = std::clamp(u, 0.f, 1.f);
		else m_app.seek(std::max(0.f, u + m_f.trackStart));
		break;
	}
	case Drag::Key: {
		if (doc.sel.key < 0 || doc.sel.key >= int(keyCount(*prop)))
			break;
		float u = uOf(e.pos.x);
		if (m_f.normalized) u = std::clamp(e.mods.shift ? u : std::round(u * 100.f) / 100.f, 0.f, 1.f);
		else if (!e.mods.shift) u = snapTime(u);
		float v = vOf(e.pos.y);
		if (e.mods.command()) {
			// fine: keep time, only value
			u = keyTime(*prop, size_t(doc.sel.key));
		}
		doc.sel.key = int(moveKey(*prop, size_t(doc.sel.key), u, m_dragComponent, v));
		break;
	}
	default: break;
	}
}

void CurveView::mouseUp(const MouseEvent&)
{
	m_drag = Drag::None;
	m_frozen = false;
}

void CurveView::wheel(glm::vec2 pos, float delta, const Modifiers& mods)
{
	Document& doc = m_app.doc();
	if (mods.shift || m_f.normalized) {
		// zoom values around the mouse
		const float v = vOf(pos.y);
		const float s = std::pow(0.87f, delta);
		m_v0 = v + (m_v0 - v) * s;
		m_v1 = v + (m_v1 - v) * s;
		m_userZoom = true;
		return;
	}
	doc.view.zoom(delta, pos.x, m_area.x0 + TimelineView::kHeaderWidth);
}

void CurveView::menu(const std::string& id, int index)
{
	Document& doc = m_app.doc();
	const Property* prop = doc.prop();
	if (!prop || !isCurve(*prop))
		return;
	if (id == "curves.key") {
		if (m_menuKey < 0 || m_menuKey >= int(keyCount(*prop)))
			return;
		if (index >= 0 && index <= 2) {
			setKeyInterp(*prop, size_t(m_menuKey), Interp(index));
		} else if (index == 3) {
			removeKey(*prop, size_t(m_menuKey));
			doc.sel.key = -1;
		}
	} else if (id == "curves.curve") {
		if (index == 0) {
			clearKeys(*prop, doc.propTime(*prop, m_app.time()));
			doc.sel.key = -1;
		} else if (index == 1) {
			m_userZoom = false;
		}
	}
}

} // namespace fx
