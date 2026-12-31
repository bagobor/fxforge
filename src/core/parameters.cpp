#include "core/parameters.h"

#include <cstdlib>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>

namespace fx {

namespace {

/// Calls f with each stored value of the property: the constant and the keys.
template <class T, class F>
void eachValue(Curve<T>& c, F f)
{
	f(c.constant);
	for (Key<T>& k : c.keys) f(k.value);
}

/// f changes `count` floats in place; what comes out is kept in range.
template <class F>
void change(const Property& p, float* v, int count, F f)
{
	for (int i = 0; i < count; ++i) {
		const float to = f(v[i], i);
		if (std::isfinite(to)) v[i] = std::clamp(to, p.min, p.max);
	}
}

template <class F>
void changeProperty(const Property& p, F f)
{
	switch (p.kind) {
	case PropKind::Float: change(p, static_cast<float*>(p.ptr), 1, f); break;
	case PropKind::Int: {
		float v = float(*static_cast<int*>(p.ptr));
		change(p, &v, 1, f);
		*static_cast<int*>(p.ptr) = int(std::lround(v));
		break;
	}
	case PropKind::Vec3: change(p, &static_cast<glm::vec3*>(p.ptr)->x, 3, f); break;
	case PropKind::FloatCurve: eachValue(*static_cast<FloatCurve*>(p.ptr), [&](float& v) { change(p, &v, 1, f); }); break;
	case PropKind::Vec3Curve: eachValue(*static_cast<Vec3Curve*>(p.ptr), [&](glm::vec3& v) { change(p, &v.x, 3, f); }); break;
	// the alpha is the shape's, not the colour's
	case PropKind::ColorCurve: eachValue(*static_cast<ColorCurve*>(p.ptr), [&](glm::vec4& v) { change(p, &v.x, 3, f); }); break;
	default: break;
	}
}

float combine(LinkMode mode, float authored, float by)
{
	switch (mode) {
	case LinkMode::Multiply: return authored * by;
	case LinkMode::Replace: return by;
	case LinkMode::Add: return authored + by;
	}
	return authored;
}

void apply(const Parameter& parameter, const ParameterLink& link, const Property& p)
{
	if (parameter.kind == ParameterKind::Color) {
		changeProperty(p, [&](float v, int i) { return combine(link.mode, v, parameter.color[i]); });
		return;
	}
	const float span = parameter.max - parameter.min;
	const float share = span > 0.f ? std::clamp((parameter.value - parameter.min) / span, 0.f, 1.f) : 1.f;
	const float by = link.from + (link.to - link.from) * share;
	changeProperty(p, [&](float v, int) { return combine(link.mode, v, by); });
}

bool linked(const Effect& e)
{
	return std::any_of(e.parameters.begin(), e.parameters.end(), [](const Parameter& p) { return !p.links.empty(); });
}

} // namespace

bool linkable(const Property& p, ParameterKind kind)
{
	if (p.readOnly || !p.ptr) return false;
	if (kind == ParameterKind::Color)
		return p.isColor && (p.kind == PropKind::Vec3 || p.kind == PropKind::ColorCurve);
	// When a clip or an event plays, and the size a simulation is built
	// around, are fixed while the effect runs.
	if (p.id == "track.start" || p.id == "track.end" || p.id == "emitter.physics.radius" || p.id == "baked.fps"
		|| p.id.starts_with("event"))
		return false;
	switch (p.kind) {
	case PropKind::Float:
	case PropKind::Vec3:
	case PropKind::FloatCurve:
	case PropKind::Vec3Curve:
	case PropKind::ColorCurve: return true;
	case PropKind::Int: return p.id == "emitter.burstCount";
	default: return false;
	}
}

bool findLinked(Effect& effect, const Parameter& parameter, const ParameterLink& link, Property& out, std::string* why)
{
	auto fail = [&](std::string text) {
		if (why) *why = std::move(text);
		return false;
	};
	Track* t = effect.find(link.track);
	if (!t) return fail("no track with id " + std::to_string(link.track));
	const auto props = trackProperties(*t);
	const Property* p = findProperty(props, link.property);
	if (!p || p->kind == PropKind::Section) return fail("\"" + t->name + "\" has no " + link.property);
	if (!linkable(*p, parameter.kind))
		return fail(std::string("a ") + toString(parameter.kind) + " cannot act on " + link.property);
	out = *p;
	return true;
}

const ParameterLink* linkTo(const Parameter& parameter, uint32_t track, const std::string& property)
{
	for (const ParameterLink& l : parameter.links)
		if (l.track == track && l.property == property) return &l;
	return nullptr;
}

int linkParameter(Effect& effect, int parameter, uint32_t track, const std::string& property)
{
	if (parameter >= int(effect.parameters.size())) return -1;
	ParameterLink link;
	link.track = track;
	link.property = property;
	Property p;
	if (parameter >= 0) {
		Parameter& to = effect.parameters[size_t(parameter)];
		if (to.kind == ParameterKind::Color) link.mode = LinkMode::Replace;
		if (!findLinked(effect, to, link, p)) return -1;
		if (!linkTo(to, track, property)) to.links.push_back(link);
		return parameter;
	}
	Parameter made;
	made.kind = ParameterKind::Color;
	if (findLinked(effect, made, link, p)) {
		link.mode = LinkMode::Replace;
		made.name = "color";
		made.color = glm::vec3(getValue(p, 0.f));
	} else {
		made.kind = ParameterKind::Number;
		if (!findLinked(effect, made, link, p)) return -1;
		made.name = p.label.substr(0, p.label.find(" /"));
	}
	made.links.push_back(link);
	effect.parameters.push_back(std::move(made));
	effect.settle();	// gives it a name of its own
	return int(effect.parameters.size()) - 1;
}

void unlinkParameter(Effect& effect, int parameter, uint32_t track, const std::string& property)
{
	if (parameter < 0 || parameter >= int(effect.parameters.size())) return;
	std::erase_if(effect.parameters[size_t(parameter)].links,
		[&](const ParameterLink& l) { return l.track == track && l.property == property; });
}

void applyParameters(Effect& effect)
{
	Property p;
	for (const Parameter& parameter : effect.parameters)
		for (const ParameterLink& link : parameter.links)
			if (findLinked(effect, parameter, link, p)) apply(parameter, link, p);
}

// A name can come to mean the other kind while the effect is edited: what was
// set for the old one no longer counts.
const LiveEffect::Value* LiveEffect::find(const Parameter& p) const
{
	const auto it = m_values.find(p.name);
	return it != m_values.end() && it->second.kind == p.kind ? &it->second : nullptr;
}

LiveEffect::Value& LiveEffect::make(const Parameter& p)
{
	if (!find(p)) {
		m_values[p.name] = { p.kind };
		m_dirty = true;
	}
	return m_values[p.name];
}

bool LiveEffect::set(const Effect& effect, const std::string& name, float value)
{
	const Parameter* p = effect.findParameter(name);
	if (!p || p->kind != ParameterKind::Number || !std::isfinite(value)) return false;
	value = std::clamp(value, p->min, std::max(p->min, p->max));
	Value& v = make(*p);
	m_dirty = m_dirty || v.number != value;
	v.number = value;
	return true;
}

bool LiveEffect::set(const Effect& effect, const std::string& name, const glm::vec3& color)
{
	const Parameter* p = effect.findParameter(name);
	if (!p || p->kind != ParameterKind::Color) return false;
	for (int i = 0; i < 3; ++i)
		if (!std::isfinite(color[i])) return false;
	const glm::vec3 value = glm::clamp(color, glm::vec3(0.f), glm::vec3(16.f));
	Value& v = make(*p);
	m_dirty = m_dirty || v.color != value;
	v.color = value;
	return true;
}

void LiveEffect::clear()
{
	m_dirty = m_dirty || !m_values.empty();
	m_values.clear();
}

void LiveEffect::clear(const std::string& name)
{
	if (m_values.erase(name)) m_dirty = true;
}

float LiveEffect::number(const Effect& effect, const std::string& name) const
{
	const Parameter* p = effect.findParameter(name);
	if (!p || p->kind != ParameterKind::Number) return 0.f;
	const Value* v = find(*p);
	return v ? std::clamp(v->number, p->min, std::max(p->min, p->max)) : p->value;
}

glm::vec3 LiveEffect::color(const Effect& effect, const std::string& name) const
{
	const Parameter* p = effect.findParameter(name);
	if (!p || p->kind != ParameterKind::Color) return glm::vec3(0.f);
	const Value* v = find(*p);
	return v ? v->color : p->color;
}

void LiveEffect::setValues(Effect& to) const
{
	for (size_t i = 0; i < to.parameters.size(); ++i) {
		Parameter& p = to.parameters[i];
		if (p.kind == ParameterKind::Number) p.value = number(m_source, m_source.parameters[i].name);
		else p.color = color(m_source, m_source.parameters[i].name);
	}
}

const Effect& LiveEffect::resolve(const Effect& effect)
{
	if (!linked(effect)) {
		m_ready = false;
		return effect;
	}
	if (!m_ready || m_source != effect) {
		m_source = effect;
		m_live = effect;
		m_ready = true;
	} else if (m_dirty) {
		// the tracks the parameters act on, as they were authored
		std::set<uint32_t> ids;
		for (const Parameter& p : m_source.parameters)
			for (const ParameterLink& l : p.links) ids.insert(l.track);
		for (size_t i = 0; i < m_source.tracks.size(); ++i)
			if (ids.contains(m_source.tracks[i].id)) m_live.tracks[i] = m_source.tracks[i];
	} else {
		return m_live;
	}
	m_dirty = false;
	setValues(m_live);
	applyParameters(m_live);
	return m_live;
}

int findParameter(const Effect& effect, const std::string& text)
{
	const auto& all = effect.parameters;
	size_t at = 0;
	const auto [end, err] = std::from_chars(text.data(), text.data() + text.size(), at);
	if (err == std::errc() && end == text.data() + text.size() && at < all.size()) return int(at);
	for (size_t i = 0; i < all.size(); ++i)
		if (all[i].name == text) return int(i);
	return -1;
}

bool setParameterValue(Effect& effect, const std::string& name, const std::string& text, std::string& error)
{
	const auto it = std::find_if(effect.parameters.begin(), effect.parameters.end(), [&](const Parameter& p) { return p.name == name; });
	if (it == effect.parameters.end()) {
		error = "the effect has no parameter \"" + name + "\"";
		if (!effect.parameters.empty()) error += " (it has:";
		for (const Parameter& p : effect.parameters) error += (&p == &effect.parameters.front() ? " " : ", ") + p.name;
		if (!effect.parameters.empty()) error += ")";
		return false;
	}
	std::vector<float> values;
	if (text.size() == 7 && text[0] == '#' && text.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos) {
		const unsigned long rgb = std::strtoul(text.c_str() + 1, nullptr, 16);
		for (const int shift : { 16, 8, 0 }) values.push_back(float((rgb >> shift) & 0xff) / 255.f);
	} else {
		for (const char* at = text.c_str();;) {
			char* end = nullptr;
			const float v = std::strtof(at, &end);
			if (end == at || !std::isfinite(v) || (*end && *end != ',')) {
				values.clear();
				break;
			}
			values.push_back(v);
			if (!*end) break;
			at = end + 1;
		}
	}
	if (it->kind == ParameterKind::Number) {
		if (values.size() != 1) {
			error = "the parameter \"" + name + "\" takes a number, not \"" + text + "\"";
			return false;
		}
		it->value = std::clamp(values[0], it->min, it->max);
		return true;
	}
	if (values.size() != 3) {
		error = "the parameter \"" + name + "\" takes a colour, #rrggbb or r,g,b, not \"" + text + "\"";
		return false;
	}
	for (int i = 0; i < 3; ++i) it->color[i] = std::clamp(values[size_t(i)], 0.f, 16.f);
	return true;
}

} // namespace fx
