#include "editor/timeline_view.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace fx {

std::string formatNumber(float v, int maxDecimals)
{
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%.*f", maxDecimals, double(v));
	std::string s = buf;
	if (s.find('.') != std::string::npos) {
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	if (s == "-0") s = "0";
	return s;
}

float tickStep(float pxPerUnit, float minPx)
{
	const float raw = minPx / std::max(pxPerUnit, 1e-6f);
	const float p = std::pow(10.f, std::floor(std::log10(raw)));
	for (float m : { 1.f, 2.f, 5.f, 10.f })
		if (p * m >= raw) return p * m;
	return p * 10.f;
}

namespace {

const char* typeLetter(TrackType t)
{
	switch (t) {
	case TrackType::Particles: return "P";
	case TrackType::BakedParticles: return "B";
	case TrackType::Mesh: return "M";
	case TrackType::Sound: return "S";
	case TrackType::Events: return "E";
	}
	return "?";
}

Box toggleBox(const Box& row, int i)	// i: 0 enabled, 1 solo
{
	const float x1 = row.x0 + TimelineView::kHeaderWidth - 6.f - float(i) * 20.f;
	return { x1 - 16.f, row.y0 + 4.f, x1, row.y1 - 4.f };
}

} // namespace

int TimelineView::rowAt(float y) const
{
	const float top = m_area.y0 + kRulerHeight - m_scroll;
	if (y < m_area.y0 + kRulerHeight)
		return -1;
	const int i = int(std::floor((y - top) / kRowHeight));
	return i >= 0 && i < int(m_app.doc().effect.tracks.size()) ? i : -1;
}

Box TimelineView::rowBox(int i) const
{
	const float y = m_area.y0 + kRulerHeight - m_scroll + float(i) * kRowHeight;
	return { m_area.x0, y, m_area.x1, y + kRowHeight };
}

void TimelineView::draw(Painter& p, const Box& area)
{
	m_area = area;
	Document& doc = m_app.doc();
	p.rect(area, theme::panel);

	// track rows
	const Box rows{ area.x0, area.y0 + kRulerHeight, area.x1, area.y1 };
	p.pushClip(rows);
	for (size_t i = 0; i < doc.effect.tracks.size(); ++i)
		drawTrack(p, doc.effect.tracks[i], int(i));
	if (doc.effect.tracks.empty())
		p.text({ contentX0() + 12.f, rows.y0 + 8.f, area.x1, rows.y0 + 32.f }, "No tracks: add one with + Track", theme::dim);

	// past the effect's end
	const float endX = doc.view.toX(doc.effect.duration, contentX0());
	if (endX < area.x1)
		p.rect({ std::max(endX, contentX0()), rows.y0, area.x1, rows.y1 }, theme::withAlpha(theme::border, 0.45f));
	p.popClip();

	drawRuler(p, { area.x0, area.y0, area.x1, area.y0 + kRulerHeight });

	// header column border and playhead
	p.line({ contentX0(), area.y0 }, { contentX0(), area.y1 }, theme::border);
	const float px = doc.view.toX(m_app.time(), contentX0());
	if (px >= contentX0() && px <= area.x1) {
		p.pushClip({ contentX0(), area.y0, area.x1, area.y1 });
		p.line({ px, area.y0 }, { px, area.y1 }, theme::playhead, 1.5f);
		p.diamond({ px, area.y0 + 6.f }, 6.f, theme::playhead);
		p.popClip();
	}
	p.frame(area, theme::border);
}

void TimelineView::drawRuler(Painter& p, const Box& r)
{
	Document& doc = m_app.doc();
	p.rect(r, theme::header);
	p.text({ r.x0 + 8.f, r.y0, r.x0 + kHeaderWidth, r.y1 }, "TRACKS", theme::dim, Align::Left, true);
	const char* timeText = nullptr;
	char buf[48];
	std::snprintf(buf, sizeof(buf), "%.2f / %.2f s", double(m_app.time()), double(doc.effect.duration));
	timeText = buf;
	p.text({ r.x0, r.y0, r.x0 + kHeaderWidth - 8.f, r.y1 }, timeText, theme::text, Align::Right, true);

	const Box c{ contentX0(), r.y0, r.x1, r.y1 };
	p.pushClip(c);
	const float step = tickStep(doc.view.pxPerSec, 60.f);
	const float minor = step / 5.f;
	const float tFirst = std::floor(doc.view.t0 / minor) * minor;
	const float tLast = doc.view.toTime(r.x1, contentX0());
	for (float t = tFirst; t <= tLast; t += minor) {
		const float x = std::round(doc.view.toX(t, contentX0()));
		const bool major = std::abs(std::remainder(t, step)) < minor * 0.25f;
		p.line({ x, r.y1 - (major ? 8.f : 4.f) }, { x, r.y1 }, major ? theme::text : theme::dim);
		if (major)
			p.text({ x + 3.f, r.y0, x + 60.f, r.y1 - 6.f }, formatNumber(t, 2), theme::dim, Align::Left, true);
	}
	p.popClip();
	p.line({ r.x0, r.y1 }, { r.x1, r.y1 }, theme::border);
}

void TimelineView::drawTrack(Painter& p, const Track& t, int index)
{
	Document& doc = m_app.doc();
	const Box row = rowBox(index);
	if (row.y1 < m_area.y0 || row.y0 > m_area.y1)
		return;
	const bool selected = doc.sel.track == t.id;
	const bool audible = doc.effect.audible(t);
	const glm::vec4 col = trackColor(int(t.type()));

	const glm::vec4 rowBg = selected ? glm::mix(theme::panel, theme::select, 0.35f) : (index % 2 ? theme::panelAlt : theme::panel);
	p.rect(row, rowBg);
	p.line({ row.x0, row.y1 - 0.5f }, { row.x1, row.y1 - 0.5f }, theme::border);

	// header: type chip, name, enable and solo toggles
	const Box chip{ row.x0 + 6.f, row.y0 + 5.f, row.x0 + 20.f, row.y1 - 5.f };
	p.roundRect(chip, audible ? col : theme::withAlpha(col, 0.35f), theme::radius);
	p.text(chip, typeLetter(t.type()), theme::bg, Align::Center, true);
	p.text({ chip.x1 + 6.f, row.y0, row.x0 + kHeaderWidth - 48.f, row.y1 }, t.name,
		audible ? theme::text : theme::dim);
	const Box en = toggleBox(row, 1), so = toggleBox(row, 0);
	p.roundRect(en, t.enabled ? theme::withAlpha(theme::accent, 0.85f) : theme::field, theme::radius);
	p.text(en, "E", t.enabled ? theme::bg : theme::dim, Align::Center, true);
	p.roundRect(so, t.solo ? glm::vec4(0.95f, 0.85f, 0.3f, 1.f) : theme::field, theme::radius);
	p.text(so, "S", t.solo ? theme::bg : theme::dim, Align::Center, true);

	// the clip
	p.pushClip({ contentX0(), row.y0, m_area.x1, row.y1 });
	const float x0 = doc.view.toX(t.start, contentX0());
	const float x1 = doc.view.toX(t.end, contentX0());
	const Box bar{ x0, row.y0 + 3.f, std::max(x1, x0 + 2.f), row.y1 - 3.f };
	glm::vec4 fill = col * glm::vec4(0.55f, 0.55f, 0.55f, 1.f);
	// a muted bar fades into the row; opaque, as the border lies under the fill
	if (!audible) fill = glm::mix(rowBg, fill, 0.35f);
	// the border is drawn with the bar: a rounded box over a larger one
	const float borderWidth = selected ? 1.5f : 1.f;
	p.roundRect(bar, fill, theme::radius, selected ? theme::accent : theme::withAlpha(col, 0.9f), borderWidth);
	// ramps and key ticks stay inside the border, clear of the round corners
	const Box inside = bar.inset(borderWidth);
	p.pushClip(inside);
	if (t.type() != TrackType::Events) {
		// fade ramps as lines from the bottom corner to the top
		const float fi = t.fadeIn * doc.view.pxPerSec, fo = t.fadeOut * doc.view.pxPerSec;
		const glm::vec4 ramp = theme::withAlpha(col, 0.9f);
		if (fi > 1.f) p.line({ bar.x0, bar.y1 }, { bar.x0 + fi, bar.y0 }, ramp, 1.5f);
		if (fo > 1.f) p.line({ bar.x1 - fo, bar.y0 }, { bar.x1, bar.y1 }, ramp, 1.5f);
	}

	// key ticks of the track's curves over track time
	Track& mt = *doc.effect.find(t.id);
	for (const Property& prop : trackProperties(mt)) {
		// a clip too short for a tick inside its border shows none
		if (inside.w() <= 2.f || !isCurve(prop) || prop.normalized)
			continue;
		const size_t n = keyCount(prop);
		for (size_t k = 0; k < n; ++k) {
			// a key on the clip's edge is drawn just inside it
			const float kx = std::clamp(doc.view.toX(t.start + keyTime(prop, k), contentX0()), inside.x0 + 1.f, inside.x1 - 1.f);
			const bool sel = selected && prop.id == doc.sel.prop;
			p.roundRect({ kx - 1.f, inside.y1 - 6.f, kx + 1.f, inside.y1 - 1.f }, sel ? theme::key : theme::withAlpha(theme::text, 0.6f), 1.f);
		}
	}
	p.popClip();
	// events
	if (const auto* ev = t.as<EventTrackData>()) {
		for (size_t i = 0; i < ev->events.size(); ++i) {
			const float ex = doc.view.toX(t.start + ev->events[i].time, contentX0());
			const bool sel = selected && doc.sel.event == int(i);
			// a dark rim keeps the diamond apart from the bar's border and fill
			const glm::vec2 at{ ex, row.y0 + kRowHeight * 0.5f };
			p.diamond(at, 7.5f, theme::border);
			p.diamond(at, 6.f, sel ? theme::accent : theme::key);
			p.text({ ex + 10.f, row.y0, ex + 140.f, row.y1 }, ev->events[i].name, theme::text, Align::Left, true);
		}
	}
	p.popClip();
}

void TimelineView::mouseDown(const MouseEvent& e)
{
	Document& doc = m_app.doc();
	m_drag = Drag::None;
	const float cx = contentX0();
	const float t = doc.view.toTime(e.pos.x, cx);

	if (e.button == 2 || (e.button == 0 && e.mods.alt)) {
		m_drag = Drag::Pan;
		m_grabX = e.pos.x;
		m_origT0 = doc.view.t0;
		return;
	}
	if (e.pos.y < m_area.y0 + kRulerHeight) {
		if (e.button == 0 && e.pos.x >= cx) {
			m_drag = Drag::Scrub;
			m_app.seek(std::max(0.f, t));
		}
		return;
	}
	const int row = rowAt(e.pos.y);
	if (row < 0) {
		if (e.button == 0 && e.pos.x < cx)
			doc.select(0);
		return;
	}
	Track& tr = doc.effect.tracks[size_t(row)];
	doc.select(tr.id);

	if (e.button == 1) {
		m_menuTrack = tr.id;
		std::vector<std::string> items = { "Duplicate", "Delete", "Move up", "Move down" };
		if (tr.type() == TrackType::Particles) items.push_back("Bake to cache");
		if (tr.type() == TrackType::BakedParticles) items.push_back("Re-bake");
		if (tr.type() == TrackType::BakedParticles) items.push_back("Back to dynamic");
		m_app.showMenu("timeline.track", items);
		return;
	}
	if (e.button != 0)
		return;

	const Box rb = rowBox(row);
	if (e.pos.x < cx) {
		if (toggleBox(rb, 1).contains(e.pos)) tr.enabled = !tr.enabled;
		else if (toggleBox(rb, 0).contains(e.pos)) tr.solo = !tr.solo;
		return;
	}

	// events take the click first
	if (auto* ev = tr.as<EventTrackData>()) {
		for (size_t i = 0; i < ev->events.size(); ++i) {
			const float ex = doc.view.toX(tr.start + ev->events[i].time, cx);
			if (std::abs(e.pos.x - ex) <= 7.f) {
				doc.sel.event = int(i);
				m_drag = Drag::Event;
				m_dragTrack = tr.id;
				m_dragEvent = int(i);
				m_grabTime = t;
				m_origEvent = ev->events[i].time;
				return;
			}
		}
		if (e.doubleClick && t >= tr.start && t <= tr.end) {
			EventKey k;
			k.time = snapTime(std::max(0.f, t - tr.start));
			k.name = "event" + std::to_string(ev->events.size() + 1);
			ev->events.push_back(k);
			doc.sel.event = int(ev->events.size()) - 1;
			doc.refresh();
			m_app.status("Added event \"" + k.name + "\"");
			return;
		}
	}

	const float x0 = doc.view.toX(tr.start, cx), x1 = doc.view.toX(tr.end, cx);
	if (e.pos.x < x0 - 6.f || e.pos.x > x1 + 6.f) {
		// empty part of the row scrubs
		m_drag = Drag::Scrub;
		m_app.seek(std::max(0.f, t));
		return;
	}
	m_dragTrack = tr.id;
	m_grabTime = t;
	m_origStart = tr.start;
	m_origEnd = tr.end;
	if (std::abs(e.pos.x - x0) <= 6.f) m_drag = Drag::TrimStart;
	else if (std::abs(e.pos.x - x1) <= 6.f) m_drag = Drag::TrimEnd;
	else m_drag = Drag::Move;
}

void TimelineView::mouseDrag(const MouseEvent& e)
{
	Document& doc = m_app.doc();
	const float cx = contentX0();
	const float t = doc.view.toTime(e.pos.x, cx);
	auto snap = [&](float v) { return e.mods.shift ? v : snapTime(v); };

	if (m_drag == Drag::Pan) {
		doc.view.t0 = m_origT0 - (e.pos.x - m_grabX) / doc.view.pxPerSec;
		return;
	}
	if (m_drag == Drag::Scrub) {
		m_app.seek(std::clamp(t, 0.f, doc.effect.duration));
		return;
	}
	Track* tr = doc.effect.find(m_dragTrack);
	if (!tr)
		return;
	const float d = t - m_grabTime;
	switch (m_drag) {
	case Drag::Move: {
		const float len = m_origEnd - m_origStart;
		tr->start = std::max(0.f, snap(m_origStart + d));
		tr->end = tr->start + len;
		break;
	}
	case Drag::TrimStart:
		tr->start = std::clamp(snap(m_origStart + d), 0.f, tr->end - 1.f / 60.f);
		break;
	case Drag::TrimEnd:
		tr->end = std::max(snap(m_origEnd + d), tr->start + 1.f / 60.f);
		break;
	case Drag::Event:
		if (auto* ev = tr->as<EventTrackData>(); ev && m_dragEvent < int(ev->events.size()))
			ev->events[size_t(m_dragEvent)].time = std::max(0.f, snap(m_origEvent + d));
		break;
	default: break;
	}
}

void TimelineView::mouseUp(const MouseEvent&)
{
	m_drag = Drag::None;
}

void TimelineView::wheel(glm::vec2 pos, float delta, const Modifiers& mods)
{
	Document& doc = m_app.doc();
	if (pos.x < contentX0() || mods.shift) {
		const float rowsH = float(doc.effect.tracks.size()) * kRowHeight;
		const float visible = m_area.h() - kRulerHeight;
		m_scroll = std::clamp(m_scroll - delta * kRowHeight, 0.f, std::max(0.f, rowsH - visible + 8.f));
		return;
	}
	doc.view.zoom(delta, pos.x, contentX0());
}

void TimelineView::menu(const std::string& id, int index)
{
	if (id != "timeline.track")
		return;
	Document& doc = m_app.doc();
	Track* tr = doc.effect.find(m_menuTrack);
	if (!tr)
		return;
	doc.select(tr->id);
	const TrackType type = tr->type();
	switch (index) {
	case 0: m_app.command("duplicate"); break;
	case 1: m_app.command("delete"); break;
	case 2: m_app.command("moveup"); break;
	case 3: m_app.command("movedown"); break;
	case 4: m_app.command("bake"); break;
	case 5:
		if (type == TrackType::BakedParticles) m_app.command("unbake");
		break;
	default: break;
	}
}

} // namespace fx
