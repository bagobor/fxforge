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
	case TrackType::Force: return "F";
	case TrackType::Collider: return "C";
	case TrackType::Decal: return "D";
	case TrackType::Ribbon: return "R";
	case TrackType::Light: return "L";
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
	const float top = rowsTop() - m_scroll;
	if (y < rowsTop())
		return -1;
	const int i = int(std::floor((y - top) / kRowHeight));
	return i >= 0 && i < int(m_app.doc().effect.tracks.size()) ? i : -1;
}

Box TimelineView::rowBox(int i) const
{
	const float y = rowsTop() - m_scroll + float(i) * kRowHeight;
	return { m_area.x0, y, m_area.x1, y + kRowHeight };
}

float TimelineView::rowsHeight() const
{
	return float(m_app.doc().effect.tracks.size()) * kRowHeight;
}

float TimelineView::maxScroll() const
{
	return std::max(0.f, rowsHeight() - (m_area.y1 - rowsTop()) + 8.f);
}

Box TimelineView::scrollThumb() const
{
	const float visible = m_area.y1 - rowsTop();
	if (maxScroll() <= 0.f || visible <= 0.f)
		return {};
	const float total = visible + maxScroll();
	const float len = std::max(visible * visible / total, 16.f);
	if (len + 4.f >= visible)
		return {};	// rows too short to carry a thumb
	const float top = rowsTop() + (visible - len) * (m_scroll / maxScroll());
	return { m_area.x1 - kScrollBarWidth + 2.f, top + 2.f, m_area.x1 - 3.f, top + len - 2.f };
}

void TimelineView::draw(Painter& p, const Box& area)
{
	m_area = area;
	Document& doc = m_app.doc();
	// tracks deleted or the panel grown since the last scroll
	m_scroll = std::clamp(m_scroll, 0.f, maxScroll());
	p.rect(area, theme::panel);

	// track rows
	const Box rows{ area.x0, rowsTop(), area.x1, area.y1 };
	p.pushClip(rows);
	for (size_t i = 0; i < doc.effect.tracks.size(); ++i)
		drawTrack(p, doc.effect.tracks[i], int(i));
	if (doc.effect.tracks.empty())
		p.text({ contentX0() + 12.f, rows.y0 + 8.f, area.x1, rows.y0 + 32.f }, "No tracks: add one with + Track", theme::dim);

	// past the effect's end
	const float endX = doc.view.toX(doc.effect.duration, contentX0());
	if (endX < area.x1)
		p.rect({ std::max(endX, contentX0()), rows.y0, area.x1, rows.y1 }, theme::withAlpha(theme::border, 0.45f));
	// the scroll bar, over the rows' right edge
	if (const Box thumb = scrollThumb(); thumb.h() > 0.f)
		p.roundRect(thumb, theme::withAlpha(theme::text, m_drag == Drag::ScrollBar ? 0.5f : 0.3f), 2.5f);
	p.popClip();

	drawRuler(p, { area.x0, area.y0, area.x1, area.y0 + kRulerHeight });
	drawStages(p, { area.x0, area.y0 + kRulerHeight, area.x1, rowsTop() });

	// header column border and playhead
	p.line({ contentX0(), area.y0 }, { contentX0(), area.y1 }, theme::border);
	const float px = doc.view.toX(m_app.time(), contentX0());
	if (px >= contentX0() && px <= area.x1) {
		p.pushClip({ contentX0(), area.y0, area.x1, area.y1 });
		p.line({ px, area.y0 }, { px, area.y1 }, theme::playhead, 1.5f);
		p.diamond({ px, area.y0 + 6.f }, 6.f, theme::playhead);
		p.popClip();
	}
	// the lap fading in during a loop crossfade
	if (const float ht = m_app.crossfadeTime(); ht >= 0.f) {
		const float hx = doc.view.toX(ht, contentX0());
		if (hx >= contentX0() && hx <= area.x1) {
			p.pushClip({ contentX0(), area.y0, area.x1, area.y1 });
			p.line({ hx, area.y0 }, { hx, area.y1 }, theme::withAlpha(theme::playhead, 0.45f), 1.f);
			p.popClip();
		}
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

Box TimelineView::groupsButton() const
{
	const float x1 = m_area.x0 + kHeaderWidth - 6.f;
	return { x1 - 56.f, m_area.y0 + kRulerHeight + 2.f, x1, rowsTop() - 3.f };
}

void TimelineView::showGroupMenu()
{
	std::vector<std::string> items;
	m_groupMenu.clear();
	for (const TrackGroup& g : m_app.doc().effect.groups) {
		items.push_back(g.name);
		m_groupMenu.push_back({ "solo-group", g.name });
	}
	items.push_back("Group marked tracks");
	m_groupMenu.push_back({ "group-marked", "" });
	items.push_back("Clear solo");
	m_groupMenu.push_back({ "solo-clear", "" });
	// then what each group can take: a line only where it would change something
	const std::vector<uint32_t> selected = m_app.doc().selected();
	for (const TrackGroup& g : m_app.doc().effect.groups) {
		const auto in = size_t(std::count_if(selected.begin(), selected.end(),
			[&](uint32_t id) { return std::find(g.tracks.begin(), g.tracks.end(), id) != g.tracks.end(); }));
		if (in < selected.size()) {
			items.push_back("Add marked to " + g.name);
			m_groupMenu.push_back({ "group-add", g.name });
		}
		// taking out every member would leave nothing: that is Delete
		if (in > 0 && in < g.tracks.size()) {
			items.push_back("Remove marked from " + g.name);
			m_groupMenu.push_back({ "group-remove", g.name });
		}
		items.push_back("Delete " + g.name);
		m_groupMenu.push_back({ "delete-group", g.name });
	}
	m_app.showMenu("timeline.groups", items);
}

void TimelineView::drawStages(Painter& p, const Box& r)
{
	Document& doc = m_app.doc();
	const Effect& e = doc.effect;
	p.rect(r, theme::panelAlt);
	p.text({ r.x0 + 8.f, r.y0, r.x0 + kHeaderWidth, r.y1 }, "STAGES", theme::dim, Align::Left, true);
	const Box groups = groupsButton();
	p.roundRect(groups, theme::field, theme::radius);
	p.text(groups, "Groups", theme::text, Align::Center, true);
	const Box c{ contentX0(), r.y0, r.x1, r.y1 };
	p.pushClip(c);
	if (e.stages.empty())
		p.text({ c.x0 + 8.f, r.y0, r.x1, r.y1 }, "double-click to add a stage", theme::withAlpha(theme::dim, 0.7f), Align::Left, true);
	const int playing = e.stageAt(m_app.time());
	for (size_t i = 0; i < e.stages.size(); ++i) {
		const Stage& s = e.stages[i];
		const float x0 = doc.view.toX(s.start, c.x0);
		const float x1 = doc.view.toX(e.stageEnd(int(i)), c.x0);
		const Box seg{ x0, r.y0 + 2.f, std::max(x1, x0 + 2.f), r.y1 - 2.f };
		const glm::vec4 base = s.loop ? theme::accent : theme::select;
		p.rect(seg, theme::withAlpha(base, int(i) == playing ? 0.42f : 0.22f));
		p.rect({ seg.x0, seg.y0, seg.x0 + 2.f, seg.y1 }, base);	// where it starts: drag to move
		// a looping stage's crossfade: its last seconds overlap its first
		if (const float cf = e.stageCrossfade(int(i)); cf > 0.f) {
			const float xa = doc.view.toX(s.start + cf, c.x0), xb = doc.view.toX(e.stageEnd(int(i)) - cf, c.x0);
			p.rect({ seg.x0 + 2.f, seg.y0, std::max(xa, seg.x0 + 2.f), seg.y1 }, theme::withAlpha(base, 0.18f));
			p.rect({ xb, seg.y0, seg.x1, seg.y1 }, theme::withAlpha(base, 0.18f));
		}
		const bool selected = doc.sel.track == 0 && doc.sel.stage == int(i);
		if (selected) p.frame(seg, theme::text);
		// the longest label that fits the segment: the colour already says it loops
		const float room = seg.x1 - seg.x0 - 10.f;
		const std::string number = std::to_string(i + 1), named = number + " " + s.name;
		for (const std::string& label : { s.loop ? named + "  (loop)" : named, named, number }) {
			if (p.textWidth(label, true) <= room) {
				p.text({ seg.x0 + 6.f, r.y0, seg.x1 - 2.f, r.y1 }, label, theme::text, Align::Left, true);
				break;
			}
		}
	}
	p.popClip();
	p.line({ r.x0, r.y1 - 0.5f }, { r.x1, r.y1 - 0.5f }, theme::border);
}

void TimelineView::stageMouseDown(const MouseEvent& e, float t)
{
	Document& doc = m_app.doc();
	Effect& fx = doc.effect;
	const float cx = contentX0();
	if (e.pos.x < cx) {
		if (e.button == 0) doc.select(0);
		return;
	}
	// the stage under the pointer, preferring a start edge within reach
	int at = -1, edge = -1;
	for (size_t i = 0; i < fx.stages.size(); ++i) {
		const float x0 = doc.view.toX(fx.stages[i].start, cx);
		const float x1 = doc.view.toX(fx.stageEnd(int(i)), cx);
		if (std::abs(e.pos.x - x0) <= 6.f) edge = int(i);
		if (e.pos.x >= x0 && e.pos.x < x1) at = int(i);
	}
	const int pick = edge >= 0 ? edge : at;
	auto selectStage = [&](int i) {
		doc.select(0);
		doc.sel.stage = i;
		doc.refresh();
	};
	if (e.button == 1) {
		m_menuStage = pick;
		m_menuTime = snapTime(std::clamp(t, 0.f, fx.duration));
		m_stageMenu.clear();
		std::vector<std::string> items;
		if (pick >= 0) {
			selectStage(pick);
			items.push_back(fx.stages[size_t(pick)].loop ? "Play once" : "Loop");
			m_stageMenu.push_back("stage-loop");
			items.push_back("Delete stage");
			m_stageMenu.push_back("delete-stage");
		}
		items.push_back("Add stage here");
		m_stageMenu.push_back("add-stage");
		m_app.showMenu("timeline.stage", items);
		return;
	}
	if (e.button != 0)
		return;
	if (e.doubleClick) {
		if (t >= 0.f && t <= fx.duration) m_app.command("add-stage", { formatNumber(e.mods.shift ? t : snapTime(t), 4) });
		return;
	}
	if (pick < 0)
		return;
	selectStage(pick);
	if (edge >= 0) {
		m_drag = Drag::Stage;
		m_dragStage = edge;
		m_grabTime = t;
		m_origStart = fx.stages[size_t(edge)].start;
	} else {
		m_app.seek(fx.stages[size_t(pick)].start);
	}
}

void TimelineView::drawTrack(Painter& p, const Track& t, int index)
{
	Document& doc = m_app.doc();
	const Box row = rowBox(index);
	if (row.y1 < m_area.y0 || row.y0 > m_area.y1)
		return;
	const bool selected = doc.sel.track == t.id;
	const bool marked = std::find(doc.sel.marked.begin(), doc.sel.marked.end(), t.id) != doc.sel.marked.end();
	const bool audible = m_app.shown(t);
	const glm::vec4 col = trackColor(int(t.type()));

	const glm::vec4 rowBg = selected || marked ? glm::mix(theme::panel, theme::select, selected ? 0.35f : 0.25f)
		: (index % 2 ? theme::panelAlt : theme::panel);
	p.rect(row, rowBg);
	if (marked) p.rect({ row.x0, row.y0, row.x0 + 3.f, row.y1 }, theme::accent);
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
	// lit by the view solo; a solo saved in the file (set in the inspector)
	// keeps an outline, or the rows it dims would have no visible cause
	const glm::vec4 yellow(0.95f, 0.85f, 0.3f, 1.f);
	const bool soloed = m_app.soloed(t.id);
	p.roundRect(so, soloed ? yellow : theme::field, theme::radius);
	if (t.solo && !soloed) p.frame(so, yellow);
	p.text(so, "S", soloed ? theme::bg : theme::dim, Align::Center, true);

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
	if (e.pos.y < rowsTop()) {
		if (e.button == 0 && groupsButton().contains(e.pos)) {
			showGroupMenu();
			return;
		}
		stageMouseDown(e, t);
		return;
	}
	// the scroll bar: drag the thumb, or click above or below it to jump there;
	// off the thumb, a clip or event under the pointer keeps the click
	auto overClip = [&] {
		const int r = rowAt(e.pos.y);
		if (r < 0) return false;
		const Track& tr = doc.effect.tracks[size_t(r)];
		if (const auto* ev = tr.as<EventTrackData>())
			for (const EventKey& k : ev->events)
				if (std::abs(e.pos.x - doc.view.toX(tr.start + k.time, cx)) <= 7.f) return true;
		return e.pos.x >= doc.view.toX(tr.start, cx) - 6.f && e.pos.x <= doc.view.toX(tr.end, cx) + 6.f;
	};
	const Box thumb = scrollThumb();
	const bool onThumb = e.pos.y >= thumb.y0 - 2.f && e.pos.y <= thumb.y1 + 2.f;
	if (e.button == 0 && thumb.h() > 0.f && e.pos.x >= m_area.x1 - kScrollBarWidth && (onThumb || !overClip())) {
		if (!onThumb) {
			const float visible = m_area.y1 - rowsTop(), len = thumb.h() + 4.f;
			const float u = (e.pos.y - rowsTop() - len * 0.5f) / std::max(visible - len, 1.f);
			m_scroll = std::clamp(u, 0.f, 1.f) * maxScroll();
		}
		m_drag = Drag::ScrollBar;
		m_grabY = e.pos.y;
		m_origScroll = m_scroll;
		return;
	}
	const int row = rowAt(e.pos.y);
	if (row < 0) {
		if (e.button == 0 && e.pos.x < cx)
			doc.select(0);
		return;
	}
	Track& tr = doc.effect.tracks[size_t(row)];
	// cmd-click on a name adds the track to the selection, for a group
	if (e.button == 0 && e.mods.command() && e.pos.x < cx) {
		m_app.command("mark", { std::to_string(tr.id) });
		return;
	}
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
		else if (toggleBox(rb, 0).contains(e.pos)) m_app.command("solo", { std::to_string(tr.id) });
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
	if (m_drag == Drag::ScrollBar) {
		// the thumb follows the pointer: its free travel spans the whole scroll
		const Box thumb = scrollThumb();
		const float travel = (m_area.y1 - rowsTop()) - (thumb.h() + 4.f);
		if (travel > 0.f)
			m_scroll = std::clamp(m_origScroll + (e.pos.y - m_grabY) / travel * maxScroll(), 0.f, maxScroll());
		return;
	}
	if (m_drag == Drag::Stage) {
		// between its neighbours, so the order never changes mid-drag and
		// every stage stays at least a step long
		std::vector<Stage>& st = doc.effect.stages;
		if (m_dragStage < 0 || m_dragStage >= int(st.size())) return;
		const size_t i = size_t(m_dragStage);
		const float lo = i > 0 ? st[i - 1].start + kMinStageLength : 0.f;
		const float hi = (i + 1 < st.size() ? st[i + 1].start : doc.effect.duration) - kMinStageLength;
		if (hi < lo) return;	// no room to move
		st[i].start = std::clamp(snap(m_origStart + t - m_grabTime), lo, hi);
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
	// over the track names or the scroll bar, or with shift: scroll the rows
	const bool onBar = pos.x >= m_area.x1 - kScrollBarWidth && pos.y >= rowsTop() && maxScroll() > 0.f;
	if (pos.x < contentX0() || onBar || mods.shift) {
		m_scroll = std::clamp(m_scroll - delta * kRowHeight, 0.f, maxScroll());
		return;
	}
	doc.view.zoom(delta, pos.x, contentX0());
}

void TimelineView::menu(const std::string& id, int index)
{
	if (id == "timeline.stage") {
		if (index < 0 || index >= int(m_stageMenu.size())) return;
		const std::string& cmd = m_stageMenu[size_t(index)];
		if (cmd == "add-stage") m_app.command(cmd, { formatNumber(m_menuTime, 4) });
		else m_app.command(cmd, { std::to_string(m_menuStage) });
		return;
	}
	if (id == "timeline.groups") {
		if (index < 0 || index >= int(m_groupMenu.size())) return;
		const auto [cmd, arg] = m_groupMenu[size_t(index)];
		if (arg.empty()) m_app.command(cmd);
		else m_app.command(cmd, { arg });
		return;
	}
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
