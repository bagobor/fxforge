#include "editor/inspector.h"

#include "core/parameters.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

namespace fx {

namespace {

const char* compTag(const Property& p, int c)
{
	static const char* xyz[] = { "X", "Y", "Z", "W" };
	static const char* rgba[] = { "R", "G", "B", "A" };
	return p.isColor ? rgba[c] : xyz[c];
}

glm::vec4 compColor(const Property& p, int c)
{
	static const glm::vec4 cols[] = { { 0.95f, 0.36f, 0.36f, 1.f }, { 0.45f, 0.88f, 0.42f, 1.f },
		{ 0.4f, 0.62f, 1.f, 1.f }, { 0.8f, 0.8f, 0.8f, 1.f } };
	(void)p;
	return cols[std::clamp(c, 0, 3)];
}

bool isNumber(const Property& p)
{
	switch (p.kind) {
	case PropKind::Float: case PropKind::Int: case PropKind::Uint: case PropKind::Vec3:
	case PropKind::FloatCurve: case PropKind::Vec3Curve: case PropKind::ColorCurve:
		return true;
	default:
		return false;
	}
}

bool isInteger(const Property& p) { return p.kind == PropKind::Int || p.kind == PropKind::Uint; }

bool endsWith(const std::string& s, const char* tail)
{
	const size_t n = std::char_traits<char>::length(tail);
	return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

/// A particle's mesh or an emitter's shape mesh, of a live or a baked track.
bool isParticleModel(const Property& p) { return endsWith(p.id, ".mesh") || endsWith(p.id, ".shapeMesh"); }
/// File properties that may be left empty, offered as "-".
bool optionalFile(const Property& p) { return endsWith(p.id, ".mesh") || endsWith(p.id, "Map"); }

std::vector<std::string> fileExtensions(const Property& p)
{
	if (p.id == "mesh.model" || isParticleModel(p)) return { ".glb", ".gltf" };
	if (p.id == "sound.file") return { ".wav", ".mp3", ".flac" };
	return { ".png", ".jpg", ".jpeg", ".tga" };
}

/// What a file property holds, for its dialog's title.
const char* fileKind(const Property& p)
{
	if (p.id == "mesh.model" || isParticleModel(p)) return "model";
	return p.id == "sound.file" ? "sound" : "texture";
}

/// The last line of a file menu: any file on the disk, in the system's dialog.
const char* const kBrowse = "Browse...";
const char* const kKeyLines[] = { "Key value here", "Remove key here", "Clear all keys" };

} // namespace

const Property* Inspector::find(const std::string& id) const { return findProperty(m_app.doc().props, id); }

float Inspector::time(const Property& prop) { return m_app.doc().propTime(prop, m_app.time()); }

std::string Inspector::valueText(const Property& prop, int component) const
{
	const float t = const_cast<Inspector*>(this)->time(prop);
	const float v = getValue(prop, t)[component];
	if (isInteger(prop))
		return std::to_string(static_cast<long long>(std::llround(v)));
	return formatNumber(v, 3);
}

void Inspector::draw(Painter& p, const Box& area)
{
	m_area = area;
	m_hits.clear();
	Document& doc = m_app.doc();
	p.rect(area, theme::panel);

	// title bar
	const Box title{ area.x0, area.y0, area.x1, area.y0 + 28.f };
	p.rect(title, theme::header);
	if (const Track* t = doc.track()) {
		p.roundRect({ title.x0 + 8.f, title.y0 + 8.f, title.x0 + 20.f, title.y1 - 8.f }, trackColor(int(t->type())), 3.f);
		p.text({ title.x0 + 26.f, title.y0, title.x1 - 110.f, title.y1 }, t->name, theme::text);
		p.text({ title.x0 + 26.f + p.textWidth(t->name) + 8.f, title.y0, title.x1 - 110.f, title.y1 },
			toString(t->type()), theme::dim, Align::Left, true);
		const Box b{ title.x1 - 104.f, title.y0 + 4.f, title.x1 - 6.f, title.y1 - 4.f };
		p.roundRect(b, theme::field, theme::radius, theme::border);
		p.text(b, "Effect settings", theme::dim, Align::Center, true);
		m_hits.push_back({ b, What::EffectButton, "", 0 });
	} else {
		p.text({ title.x0 + 10.f, title.y0, title.x1, title.y1 }, "Effect", theme::text);
		p.text({ title.x0 + 70.f, title.y0, title.x1 - 8.f, title.y1 }, "select a track to edit it", theme::dim, Align::Right, true);
	}

	const Box body{ area.x0, title.y1, area.x1, area.y1 };
	m_contentHeight = 0.f;
	for (const Property& prop : doc.props)
		m_contentHeight += prop.kind == PropKind::Section ? kRow + 6.f : kRow;
	const bool eventTrack = doc.track() && doc.track()->type() == TrackType::Events;
	const bool effectView = !doc.track();
	if (eventTrack || effectView) m_contentHeight += kRow + 12.f;
	m_scroll = std::clamp(m_scroll, 0.f, std::max(0.f, m_contentHeight - body.h() + 12.f));

	p.pushClip(body);
	float y = body.y0 - m_scroll;
	for (const Property& prop : doc.props) {
		const float h = prop.kind == PropKind::Section ? kRow + 6.f : kRow;
		const Box row{ body.x0, y, body.x1, y + h };
		if (row.y1 >= body.y0 && row.y0 <= body.y1)
			drawRow(p, prop, row);
		y += h;
	}
	if (eventTrack || effectView) {
		const Box b{ body.x0 + 10.f, y + 6.f, body.x1 - 10.f, y + 6.f + kRow };
		p.roundRect(b, theme::field, theme::radius, theme::border);
		p.text(b, eventTrack ? "+ Add event at the playhead" : "+ Add parameter", theme::text, Align::Center, true);
		m_hits.push_back({ b, eventTrack ? What::AddEvent : What::AddParameter, "", 0 });
	}
	p.popClip();

	// scroll bar
	// (none when the list is shorter than the smallest thumb)
	if (m_contentHeight > body.h() && body.h() > 7.f) {
		const float frac = body.h() / m_contentHeight;
		// at least as long as it is wide once inset, or a long list would hide it
		const float len = std::max(frac * body.h(), 7.f);
		const float top = std::max(std::min(body.y0 + (m_scroll / m_contentHeight) * body.h(), body.y1 - len), body.y0);
		p.roundRect({ body.x1 - 5.f, top + 2.f, body.x1 - 2.f, top + len - 2.f }, theme::withAlpha(theme::text, 0.25f), 1.5f);
	}
	p.frame(area, theme::border);
}

void Inspector::drawRow(Painter& p, const Property& prop, const Box& row)
{
	Document& doc = m_app.doc();
	if (prop.kind == PropKind::Section) {
		const Box h{ row.x0, row.y0 + 6.f, row.x1, row.y1 };
		p.rect(h, theme::withAlpha(theme::header, 0.7f));
		p.text({ h.x0 + 10.f, h.y0, h.x1, h.y1 }, prop.label, theme::accent, Align::Left, true);
		return;
	}
	const bool curve = isCurve(prop);
	const bool selected = doc.sel.prop == prop.id;
	if (selected)
		p.rect(row, theme::withAlpha(theme::select, 0.3f));

	const Box label{ row.x0 + 10.f, row.y0, row.x0 + kLabelWidth, row.y1 };
	// a dot marks what a parameter acts on; the row's menu names it
	if (doc.track() && std::any_of(doc.effect.parameters.begin(), doc.effect.parameters.end(),
			[&](const Parameter& q) { return linkTo(q, doc.sel.track, prop.id) != nullptr; }))
		p.roundRect({ row.x0 + 3.f, row.y0 + 9.f, row.x0 + 7.f, row.y0 + 13.f }, theme::accent, 2.f);
	p.text(label, prop.label, prop.readOnly ? theme::dim : (selected ? theme::text : theme::withAlpha(theme::text, 0.8f)));
	m_hits.push_back({ label, What::Label, prop.id, 0 });

	Box value{ row.x0 + kLabelWidth, row.y0 + 2.f, row.x1 - 10.f, row.y1 - 2.f };
	if (curve) {
		drawKeyButton(p, { value.x0, value.y0, value.x0 + 16.f, value.y1 }, prop);
		value.x0 += 20.f;
	} else {
		value.x0 += 20.f;
	}
	const float t = time(prop);

	switch (prop.kind) {
	case PropKind::Bool: {
		const Box cb{ value.x0, value.y0 + 2.f, value.x0 + 14.f, value.y0 + 16.f };
		p.roundRect(cb, theme::field, theme::radius, theme::border);
		if (getBool(prop))
			p.roundRect(cb.inset(3.f), theme::accent, 1.5f);
		m_hits.push_back({ { cb.x0 - 2.f, row.y0, value.x1, row.y1 }, What::Check, prop.id, 0 });
		break;
	}
	case PropKind::Text:
	case PropKind::Enum: {
		const bool dropdown = prop.kind == PropKind::Enum || !prop.options.empty() || prop.isFile;
		const bool list = dropdown && !prop.readOnly;
		const std::string text = prop.kind == PropKind::Enum ? prop.options[size_t(getEnum(prop))] : getText(prop);
		// A choice is a drop-down list: one box with a chevron, and a click
		// anywhere on it opens the list under it. A text that also has
		// choices (a file) keeps its typing; its chevron opens the list.
		Box f = value;
		const Box d{ value.x1 - 20.f, value.y0, value.x1, value.y1 };
		if (list && prop.kind != PropKind::Enum) f.x1 = d.x0;
		drawField(p, f, prop, 0, text, !prop.readOnly && prop.kind == PropKind::Text);
		if (list) {
			if (prop.kind != PropKind::Enum)
				p.roundRect(d, theme::field, theme::radius, theme::border);
			const glm::vec2 c{ (d.x0 + d.x1) * 0.5f, (d.y0 + d.y1) * 0.5f };
			p.polyline({ { c.x - 4.f, c.y - 2.f }, { c.x, c.y + 2.f }, { c.x + 4.f, c.y - 2.f } }, theme::dim, 1.5f);
			m_hits.push_back({ prop.kind == PropKind::Enum ? value : d, What::Dropdown, prop.id, 0 });
		}
		break;
	}
	default: {
		const int n = components(prop);
		Box f = value;
		if (prop.isColor) {
			const glm::vec4 c = getValue(prop, t);
			const Box sw{ f.x0, f.y0, f.x0 + 22.f, f.y1 };
			const glm::vec3 rgb = glm::min(glm::vec3(c), glm::vec3(1.f));
			p.roundRect(sw, glm::vec4(rgb, 1.f), theme::radius, theme::border);
			if (n == 4) {
				const Box bar = sw.inset(2.f);
				p.roundRect({ bar.x0, bar.y1 - 3.f, bar.x0 + bar.w() * std::clamp(c.a, 0.f, 1.f), bar.y1 }, glm::vec4(1.f), 1.f);
			}
			f.x0 = sw.x1 + 4.f;
		}
		const float gap = 3.f;
		const float w = (f.w() - gap * float(n - 1)) / float(n);
		for (int c = 0; c < n; ++c) {
			const Box cf{ f.x0 + float(c) * (w + gap), f.y0, f.x0 + float(c) * (w + gap) + w, f.y1 };
			drawField(p, cf, prop, c, valueText(prop, c), !prop.readOnly);
			if (n > 1)
				p.roundRect({ cf.x0 + 2.f, cf.y0 + 3.f, cf.x0 + 4.f, cf.y1 - 3.f }, compColor(prop, c), 1.f);
		}
		break;
	}
	}
}

void Inspector::drawField(Painter& p, const Box& b, const Property& prop, int component, const std::string& text, bool editable)
{
	const bool editing = m_edit.active && m_edit.prop == prop.id && m_edit.component == component;
	p.roundRect(b, editing ? theme::bg : theme::field, theme::radius, editing ? theme::accent : theme::border);
	const bool animated = isCurve(prop) && curveAnimated(prop);
	glm::vec4 col = prop.readOnly ? theme::dim : theme::text;
	if (animated && !editing) {
		// keyed here or animated between keys
		col = keyAt(prop, time(prop)) >= 0 ? theme::key : glm::vec4(0.75f, 0.8f, 0.95f, 1.f);
	}
	const Box tb{ b.x0 + 5.f, b.y0, b.x1 - 4.f, b.y1 };
	p.pushClip(b);
	if (editing) {
		const TextEdit& field = m_edit.field;
		const std::string& s = field.text();
		m_edit.stops.clear();
		float caretX = 0.f, fromX = 0.f, toX = 0.f, total = 0.f;
		for (const size_t at : field.stops()) {
			const float x = p.textWidth(s.substr(0, at), true);
			m_edit.stops.emplace_back(at, x);
			if (at == field.caret()) caretX = x;
			if (at == field.selBegin()) fromX = x;
			if (at == field.selEnd()) toX = x;
			total = x;
		}
		// a text wider than the field slides to keep the caret in sight
		const float room = std::max(tb.x1 - tb.x0 - 2.f, 1.f);
		m_edit.scroll = std::clamp(m_edit.scroll, std::max(caretX - room, 0.f), caretX);
		m_edit.scroll = std::min(m_edit.scroll, std::max(total - room, 0.f));
		m_edit.originX = tb.x0 - m_edit.scroll;
		const float x0 = m_edit.originX;
		if (field.hasSelection())
			p.rect({ x0 + fromX, b.y0 + 3.f, x0 + toX + 1.f, b.y1 - 3.f }, theme::withAlpha(theme::accent, 0.4f));
		p.text({ x0, tb.y0, x0 + total + 8.f, tb.y1 }, s, theme::text, Align::Left, true);
		p.rect({ x0 + caretX, b.y0 + 3.f, x0 + caretX + 1.f, b.y1 - 3.f }, theme::accent);
	} else {
		p.text(tb, text, col, isNumber(prop) ? Align::Right : Align::Left, true);
	}
	p.popClip();
	if (editable)
		m_hits.push_back({ b, What::Field, prop.id, component });
}

void Inspector::drawKeyButton(Painter& p, const Box& b, const Property& prop)
{
	const glm::vec2 c{ (b.x0 + b.x1) * 0.5f, (b.y0 + b.y1) * 0.5f };
	if (!curveAnimated(prop)) {
		p.diamond(c, 7.f, theme::withAlpha(theme::dim, 0.5f));
		p.diamond(c, 4.f, theme::panel);
	} else if (keyAt(prop, time(prop)) >= 0) {
		p.diamond(c, 8.f, theme::key);
	} else {
		p.diamond(c, 8.f, theme::key);
		p.diamond(c, 4.5f, theme::panel);
	}
	m_hits.push_back({ b, What::Key, prop.id, 0 });
}

void Inspector::startEdit(const Property& prop, int component)
{
	commitEdit();
	m_edit.active = true;
	m_edit.prop = prop.id;
	m_edit.component = component;
	m_edit.track = m_app.doc().sel.track;
	// the whole value starts selected: typing replaces it
	m_edit.field.set(prop.kind == PropKind::Text ? getText(prop) : valueText(prop, component));
	m_edit.scroll = 0.f;
	m_edit.stops.clear();
	m_edit.selecting = false;
}

size_t Inspector::caretAt(float x) const
{
	size_t best = 0;
	float distance = 1e9f;
	for (const auto& [at, stop] : m_edit.stops) {
		const float d = std::abs(m_edit.originX + stop - x);
		if (d < distance) { distance = d; best = at; }
	}
	return best;
}

void Inspector::commitEdit()
{
	if (!m_edit.active)
		return;
	m_edit.active = false;
	m_edit.selecting = false;
	const std::string& text = m_edit.field.text();
	Document& doc = m_app.doc();
	if (doc.sel.track != m_edit.track)
		return;
	const Property* prop = find(m_edit.prop);
	if (!prop || prop->readOnly)
		return;
	if (prop->kind == PropKind::Text) {
		setText(*prop, text);
		return;
	}
	char* end = nullptr;
	const float v = std::strtof(text.c_str(), &end);
	if (end == text.c_str() || !std::isfinite(v)) {	// strtof takes "nan" and "inf"
		m_app.status("Not a number: " + text, true);
		return;
	}
	setComponent(*prop, time(*prop), m_edit.component, v);
	doc.refresh();	// event times re-sort nothing, but ids stay; cheap
}

void Inspector::showRowMenu(const Property& prop)
{
	Document& doc = m_app.doc();
	std::vector<std::string> items;
	m_menuProp = prop.id;
	m_parameterChoices.clear();
	if (isCurve(prop)) {
		doc.sel.prop = prop.id;
		items = { kKeyLines[0], kKeyLines[1], kKeyLines[2] };
	}
	auto offer = [&](std::string line, ParameterChoice choice) {
		items.push_back(std::move(line));
		m_parameterChoices.push_back(choice);
	};
	const std::vector<Parameter>& parameters = doc.effect.parameters;
	if (doc.track()) {
		bool any = false;
		for (size_t i = 0; i < parameters.size(); ++i) {
			if (!linkable(prop, parameters[i].kind)) continue;
			const bool on = linkTo(parameters[i], doc.sel.track, prop.id);
			offer((on ? "Unlink from " : "Link to ") + parameters[i].name, { on ? ParameterChoice::Unlink : ParameterChoice::Link, int(i) });
			any = any || on;
		}
		if (!any && (linkable(prop, ParameterKind::Number) || linkable(prop, ParameterKind::Color)))
			offer("Link to a new parameter", { ParameterChoice::Link, -1 });
	} else if (prop.id.starts_with("param")) {
		const int i = std::atoi(prop.id.c_str() + 5);
		if (i < int(parameters.size())) offer("Delete " + parameters[size_t(i)].name, { ParameterChoice::Delete, i });
	}
	if (!items.empty()) m_app.showMenu("inspector.row", items);
}

void Inspector::changeParameter(const ParameterChoice& choice, const std::string& property)
{
	Document& doc = m_app.doc();
	const uint32_t track = doc.sel.track;
	int at = choice.parameter;
	std::string error;
	const auto name = [&] { return at >= 0 && at < int(doc.effect.parameters.size()) ? doc.effect.parameters[size_t(at)].name : std::string(); };
	switch (choice.what) {
	case ParameterChoice::Link:
		doc.apply("Link " + property, [&](Effect& e, std::string&) {
			at = linkParameter(e, at, track, property);
			return at >= 0;
		}, error);
		if (at >= 0) m_app.status("Linked to " + name() + ": set it in the effect settings");
		break;
	case ParameterChoice::Unlink:
		m_app.status("Unlinked from " + name());
		doc.apply("Unlink " + property, [&](Effect& e, std::string&) { unlinkParameter(e, at, track, property); return true; }, error);
		break;
	case ParameterChoice::Delete: m_app.command("delete-parameter", { std::to_string(at) }); break;
	}
}

void Inspector::mouseDown(const MouseEvent& e)
{
	Document& doc = m_app.doc();
	m_panArmed = m_panning = m_labelPress = false;
	m_pressPos = e.pos;
	m_pressScroll = m_scroll;
	if (e.button == 2)
		return;
	const Hit* hit = nullptr;
	for (const Hit& h : m_hits)
		if (h.box.contains(e.pos) && e.pos.y >= m_area.y0)
			hit = &h;
	// a click anywhere ends a text edit, unless it is on the same field
	if (m_edit.active && !(hit && hit->what == What::Field && hit->prop == m_edit.prop && hit->component == m_edit.component))
		commitEdit();
	if (!hit) {
		m_panArmed = e.button == 0;
		return;
	}
	if (hit->what == What::EffectButton) {
		doc.select(0);
		return;
	}
	if (hit->what == What::AddEvent) {
		m_app.command("addevent");
		return;
	}
	if (hit->what == What::AddParameter) {
		m_app.command("add-parameter");
		return;
	}
	const Property* prop = find(hit->prop);
	if (!prop)
		return;
	if (e.button == 1) {
		showRowMenu(*prop);
		return;
	}
	const float t = time(*prop);
	switch (hit->what) {
	case What::Label:
		if (isCurve(*prop)) {
			doc.sel.prop = prop->id;
			doc.sel.key = -1;
			m_labelPress = true;
		}
		m_panArmed = true;
		break;
	case What::Key: {
		doc.sel.prop = prop->id;
		if (e.mods.shift) {
			clearKeys(*prop, t);
			doc.sel.key = -1;
		} else if (const int k = keyAt(*prop, t); k >= 0) {
			removeKey(*prop, size_t(k));
			doc.sel.key = -1;
		} else {
			doc.sel.key = int(addKey(*prop, t));
		}
		break;
	}
	case What::Check:
		if (!prop->readOnly)
			setBool(*prop, !getBool(*prop));
		break;
	case What::Dropdown: {
		m_menuProp = prop->id;
		m_menuChoices.clear();
		m_menuBrowse = false;
		if (prop->kind == PropKind::Enum) {
			m_menuChoices = prop->options;
		} else {
			m_menuChoices = prop->options;
			if (prop->isFile)
				for (const std::string& f : m_app.listFiles(fileExtensions(*prop)))
					m_menuChoices.push_back(f);
			if (prop->id == "mesh.clipA" || prop->id == "mesh.clipB" || optionalFile(*prop))
				m_menuChoices.insert(m_menuChoices.begin(), "-");
			// the menu lists the files next to the effect; the rest of the
			// disk is one line away
			m_menuBrowse = prop->isFile && m_app.fileDialogs();
			if (m_menuBrowse)
				m_menuChoices.push_back(kBrowse);
		}
		if (m_menuChoices.empty()) {
			m_app.status("No choices found for " + prop->label, true);
			break;
		}
		// under the whole value, chevron included
		m_app.showDropdown("inspector.choice", m_menuChoices, { m_area.x0 + kLabelWidth, hit->box.y0, hit->box.x1, hit->box.y1 });
		break;
	}
	case What::Field:
		if (m_edit.active) {
			// inside the field being edited: the caret goes to the mouse, a
			// drag from here selects, and a double click takes everything
			if (e.doubleClick) {
				m_edit.field.selectAll();
			} else {
				m_edit.field.moveTo(caretAt(e.pos.x), e.mods.shift);
				m_edit.selecting = true;
			}
			break;
		}
		if (prop->kind == PropKind::Text) {
			startEdit(*prop, 0);
			break;
		}
		if (isCurve(*prop))
			doc.sel.prop = prop->id;
		m_dragging = true;
		m_moved = false;
		m_dragProp = prop->id;
		m_dragComponent = hit->component;
		m_dragStartX = e.pos.x;
		m_dragStartValue = getValue(*prop, t)[hit->component];
		break;
	default: break;
	}
}

void Inspector::mouseDrag(const MouseEvent& e)
{
	if (m_edit.active && m_edit.selecting) {
		m_edit.field.moveTo(caretAt(e.pos.x), true);
		return;
	}
	const glm::vec2 d = e.pos - m_pressPos;
	if (!m_panning && (m_panArmed || (m_dragging && !m_moved)) && std::abs(d.y) > 6.f && std::abs(d.y) > 1.5f * std::abs(d.x)) {
		m_panning = true;
		m_dragging = false;
	}
	if (m_panning) {
		// draw() keeps it in range
		m_scroll = m_pressScroll - d.y;
		return;
	}
	if (!m_dragging)
		return;
	const Property* prop = find(m_dragProp);
	if (!prop)
		return;
	const float dx = e.pos.x - m_dragStartX;
	if (!m_moved && std::abs(dx) < 3.f)
		return;
	m_moved = true;
	float scale = e.mods.shift ? 0.1f : 1.f;
	if (e.mods.command()) scale *= 10.f;
	float v = m_dragStartValue + dx * 0.5f * prop->step * scale;
	if (isInteger(*prop)) v = std::round(v);
	setComponent(*prop, time(*prop), m_dragComponent, v);
}

void Inspector::mouseUp(const MouseEvent&)
{
	m_edit.selecting = false;
	m_curvePicked = m_labelPress && !m_panning;
	m_panArmed = m_panning = m_labelPress = false;
	if (m_dragging && !m_moved) {
		// a click: type a value
		if (const Property* prop = find(m_dragProp))
			startEdit(*prop, m_dragComponent);
	}
	m_dragging = false;
}

void Inspector::wheel(glm::vec2 pos, float delta, const Modifiers& mods)
{
	if (mods.alt) {
		// step the number under the mouse
		for (const Hit& h : m_hits) {
			if (h.what != What::Field || !h.box.contains(pos))
				continue;
			const Property* prop = find(h.prop);
			if (!prop || !isNumber(*prop)) return;
			const float t = time(*prop);
			setComponent(*prop, t, h.component, getValue(*prop, t)[h.component] + delta * prop->step * (mods.shift ? 0.1f : 1.f));
			return;
		}
	}
	m_scroll -= delta * kRow * 2.f;
}

void Inspector::menu(const std::string& id, int index)
{
	Document& doc = m_app.doc();
	const Property* prop = find(m_menuProp);
	if (!prop || index < 0)
		return;
	if (id == "inspector.choice") {
		if (index >= int(m_menuChoices.size()))
			return;
		if (prop->kind == PropKind::Enum) {
			setEnum(*prop, index);
			doc.refresh();	// the rows shown depend on some choices (an emitter's shape)
			return;
		}
		if (m_menuBrowse && index + 1 == int(m_menuChoices.size())) {
			// the property is found again by its id: the dialog opens after
			// this call, and the rows may have been rebuilt by then
			m_app.browseFile(fileKind(*prop), fileExtensions(*prop), [this, id = prop->id](const std::string& file) {
				if (const Property* p = find(id)) setText(*p, file);
			});
			return;
		}
		const bool none = m_menuChoices[size_t(index)] == "-" && (prop->id == "mesh.clipB" || optionalFile(*prop));
		setText(*prop, none ? std::string() : m_menuChoices[size_t(index)]);
	} else if (id == "inspector.row") {
		const float t = time(*prop);
		const int lines = isCurve(*prop) ? int(std::size(kKeyLines)) : 0;
		if (index >= lines) {
			if (index - lines < int(m_parameterChoices.size()))
				changeParameter(m_parameterChoices[size_t(index - lines)], std::string(m_menuProp));
			return;
		}
		if (index == 0) doc.sel.key = int(addKey(*prop, t));
		else if (index == 1) {
			if (const int k = keyAt(*prop, t); k >= 0) removeKey(*prop, size_t(k));
			doc.sel.key = -1;
		} else if (index == 2) {
			clearKeys(*prop, t);
			doc.sel.key = -1;
		}
	}
}

bool Inspector::key(int k, const Modifiers& mods)
{
	if (!m_edit.active)
		return false;
	using Span = TextEdit::Span;
	TextEdit& field = m_edit.field;
	// Ctrl or Alt with an arrow jumps a word; Cmd on a Mac goes to the end
	const Span reach = mods.super ? Span::Line : (mods.ctrl || mods.alt) ? Span::Word : Span::Char;
	switch (k) {
	case GLFW_KEY_ENTER:
	case GLFW_KEY_KP_ENTER:
	case GLFW_KEY_TAB:
		commitEdit();
		return true;
	case GLFW_KEY_ESCAPE:
		m_edit.active = false;
		return true;
	case GLFW_KEY_BACKSPACE: field.erase(false, reach); return true;
	case GLFW_KEY_DELETE: field.erase(true, reach); return true;
	case GLFW_KEY_LEFT: field.move(false, reach, mods.shift); return true;
	case GLFW_KEY_RIGHT: field.move(true, reach, mods.shift); return true;
	case GLFW_KEY_HOME:
	case GLFW_KEY_UP: field.move(false, Span::Line, mods.shift); return true;
	case GLFW_KEY_END:
	case GLFW_KEY_DOWN: field.move(true, Span::Line, mods.shift); return true;
	case GLFW_KEY_A:
		if (mods.command()) field.selectAll();
		return true;
	case GLFW_KEY_C:
	case GLFW_KEY_X:
		if (mods.command() && field.hasSelection()) {
			glfwSetClipboardString(nullptr, field.selected().c_str());
			if (k == GLFW_KEY_X) field.erase(true, Span::Char);
		}
		return true;
	case GLFW_KEY_V:
		if (mods.command())
			if (const char* clip = glfwGetClipboardString(nullptr)) field.insert(std::string(clip));
		return true;
	default:
		return true;	// the field has the keyboard: no shortcuts
	}
}

bool Inspector::character(unsigned cp)
{
	if (!m_edit.active)
		return false;
	m_edit.field.insert(cp);
	return true;
}

} // namespace fx
