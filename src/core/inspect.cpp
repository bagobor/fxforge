#include "core/inspect.h"

#include "core/assets.h"
#include "core/parameters.h"
#include "core/player.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fx::inspect {

namespace {

const char* kindName(PropKind k)
{
	switch (k) {
	case PropKind::Section: return "section";
	case PropKind::Float: return "float";
	case PropKind::Int: return "int";
	case PropKind::Uint: return "uint";
	case PropKind::Bool: return "bool";
	case PropKind::Text: return "text";
	case PropKind::Enum: return "enum";
	case PropKind::Vec3: return "vec3";
	case PropKind::FloatCurve: return "float curve";
	case PropKind::Vec3Curve: return "vec3 curve";
	case PropKind::ColorCurve: return "color curve";
	}
	return "?";
}

json components(const glm::vec4& v, int n)
{
	if (n == 1)
		return tidy(v.x);
	json a = json::array();
	for (int i = 0; i < n; ++i) a.push_back(tidy(v[i]));
	return a;
}

/// 1, 3 or 4 numbers from a JSON value; a colour may leave its alpha out.
bool readComponents(const json& j, int n, glm::vec4& out)
{
	if (n == 1) {
		if (!j.is_number()) return false;
		out = glm::vec4(j.get<float>());
		return std::isfinite(out.x);
	}
	if (!j.is_array() || (int(j.size()) != n && !(n == 4 && j.size() == 3)))
		return false;
	out = glm::vec4(0.f, 0.f, 0.f, 1.f);
	for (size_t i = 0; i < j.size(); ++i) {
		if (!j[i].is_number()) return false;
		out[int(i)] = j[i].get<float>();
		if (!std::isfinite(out[int(i)])) return false;
	}
	return true;
}

void assign(float& to, const glm::vec4& v) { to = v.x; }
void assign(glm::vec3& to, const glm::vec4& v) { to = glm::vec3(v); }
void assign(glm::vec4& to, const glm::vec4& v) { to = v; }

template <class T>
bool setCurve(Curve<T>& curve, const Property& p, int n, const json& value, std::string& error)
{
	const glm::vec4 lo(p.min), hi(p.max);
	const json* constant = &value;
	const json* keys = nullptr;
	if (value.is_object()) {
		constant = value.contains("value") ? &value["value"] : nullptr;
		keys = value.contains("keys") ? &value["keys"] : nullptr;
		if (!constant && !keys) {
			error = "a curve takes a constant or {\"keys\": [[time, value, interp], ...]}";
			return false;
		}
	}
	Curve<T> next = curve;
	next.keys.clear();
	glm::vec4 v;
	if (constant) {
		if (!readComponents(*constant, n, v)) {
			error = n == 1 ? "expected a number" : "expected " + std::to_string(n) + " numbers";
			return false;
		}
		assign(next.constant, glm::clamp(v, lo, hi));
	}
	if (keys) {
		if (!keys->is_array()) {
			error = "\"keys\" is a list of [time, value, interp]";
			return false;
		}
		for (const json& k : *keys) {
			Key<T> key;
			const json* kv = nullptr;
			std::string interp = "linear";
			if (k.is_array() && k.size() >= 2 && k[0].is_number()) {
				key.time = k[0].get<float>();
				kv = &k[1];
				if (k.size() >= 3 && k[2].is_string()) interp = k[2].get<std::string>();
			} else if (k.is_object() && k.contains("time") && k["time"].is_number() && k.contains("value")) {
				key.time = k["time"].get<float>();
				kv = &k["value"];
				if (k.contains("interp") && k["interp"].is_string()) interp = k["interp"].get<std::string>();
			}
			if (!kv || !std::isfinite(key.time) || !readComponents(*kv, n, v)) {
				error = "a key is [time, value] or [time, value, interp]";
				return false;
			}
			if (!parse(interp, key.interp)) {
				error = "interp is one of step, linear, smooth (not \"" + interp + "\")";
				return false;
			}
			assign(key.value, glm::clamp(v, lo, hi));
			next.keys.push_back(key);
		}
		std::stable_sort(next.keys.begin(), next.keys.end(), [](const Key<T>& a, const Key<T>& b) { return a.time < b.time; });
		if (!constant && !next.keys.empty())
			next.constant = next.keys.front().value;
	}
	curve = std::move(next);
	return true;
}

json trackDetail(const Track& t)
{
	json d = json::object();
	auto curve = [](const FloatCurve& c) -> json {
		if (!c.animated()) return tidy(c.constant);
		return "animated";
	};
	if (const auto* p = t.as<ParticleTrackData>()) {
		const EmitterParams& e = p->emitter;
		d["shape"] = toString(e.shape);
		d["rate"] = curve(e.rate);
		if (e.burstCount > 0) d["burst"] = e.burstCount;
		d["texture"] = e.texture;
		if (!e.mesh.empty()) d["mesh"] = e.mesh;
		if (e.solved()) d["simulation"] = toString(e.simulation);
		if (e.simulation == ParticleSimulation::Fluid && e.physics.surface) d["surface"] = true;
		d["maxParticles"] = e.particleCap();
	} else if (const auto* b = t.as<BakedParticleTrackData>()) {
		d["cache"] = b->cacheFile;
		d["texture"] = b->texture;
	} else if (const auto* m = t.as<MeshTrackData>()) {
		d["model"] = m->model;
		if (!m->clipA.empty()) d["clip"] = m->clipA;
	} else if (const auto* s = t.as<SoundTrackData>()) {
		d["file"] = s->file;
		d["loop"] = s->loop;
	} else if (const auto* ev = t.as<EventTrackData>()) {
		json events = json::array();
		for (const EventKey& k : ev->events)
			events.push_back({ { "time", tidy(k.time) }, { "name", k.name }, { "payload", k.payload } });
		d["events"] = events;
	} else if (const auto* f = t.as<ForceTrackData>()) {
		d["kind"] = toString(f->kind);
		d["strength"] = curve(f->strength);
		d["radius"] = tidy(f->radius);
	} else if (const auto* c = t.as<ColliderTrackData>()) {
		d["shape"] = toString(c->shape);
	} else if (const auto* dc = t.as<DecalTrackData>()) {
		d["texture"] = dc->texture;
		d["size"] = { tidy(dc->size.x), tidy(dc->size.y), tidy(dc->size.z) };
		if (!dc->reliefMap.empty()) d["reliefMap"] = dc->reliefMap;
		if (!dc->surfaceMap.empty()) d["surfaceMap"] = dc->surfaceMap;
		if (!dc->glowMap.empty()) d["glowMap"] = dc->glowMap;
	} else if (const auto* r = t.as<RibbonTrackData>()) {
		if (r->source.empty()) d["follows"] = "its own path";
		else d["source"] = r->source;
		d["texture"] = r->texture;
		d["trail"] = tidy(r->trail);
		d["width"] = tidy(r->width);
	} else if (const auto* l = t.as<LightTrackData>()) {
		d["kind"] = toString(l->kind);
		d["intensity"] = curve(l->intensity);
		d["range"] = curve(l->range);
	}
	return d;
}

} // namespace

double tidy(float v)
{
	if (!std::isfinite(v))
		return 0.0;
	return std::round(double(v) * 1e5) / 1e5;
}

json describeEffect(const Effect& e)
{
	json out;
	out["name"] = e.name;
	out["duration"] = tidy(e.duration);
	out["loop"] = e.loop;
	out["loopCrossfade"] = tidy(e.loopCrossfade);
	out["background"] = { tidy(e.previewBackground.r), tidy(e.previewBackground.g), tidy(e.previewBackground.b) };
	if (e.glow.on())
		out["glow"] = { { "strength", tidy(e.glow.strength) }, { "threshold", tidy(e.glow.threshold) }, { "radius", tidy(e.glow.radius) } };
	json stages = json::array();
	for (size_t i = 0; i < e.stages.size(); ++i) {
		const Stage& s = e.stages[i];
		stages.push_back({ { "index", i }, { "name", s.name }, { "start", tidy(s.start) }, { "end", tidy(e.stageEnd(int(i))) },
			{ "loop", s.loop }, { "crossfade", tidy(s.crossfade) } });
	}
	out["stages"] = stages;
	if (!e.parameters.empty()) {
		json parameters = json::array();
		for (const Parameter& p : e.parameters) {
			const bool number = p.kind == ParameterKind::Number;
			json j = { { "name", p.name }, { "type", toString(p.kind) } };
			if (number) j.update({ { "value", tidy(p.value) }, { "min", tidy(p.min) }, { "max", tidy(p.max) } });
			else j["color"] = { tidy(p.color.r), tidy(p.color.g), tidy(p.color.b) };
			json links = json::array();
			for (const ParameterLink& l : p.links) {
				const Track* t = e.find(l.track);
				json jl = { { "track", t ? t->name : std::string() }, { "trackId", l.track }, { "property", l.property }, { "mode", toString(l.mode) } };
				if (number) jl.update({ { "from", tidy(l.from) }, { "to", tidy(l.to) } });
				links.push_back(std::move(jl));
			}
			j["links"] = std::move(links);
			parameters.push_back(std::move(j));
		}
		out["parameters"] = std::move(parameters);
	}
	json tracks = json::array();
	for (size_t i = 0; i < e.tracks.size(); ++i) {
		const Track& t = e.tracks[i];
		json j = { { "index", i }, { "id", t.id }, { "name", t.name }, { "type", toString(t.type()) },
			{ "enabled", t.enabled }, { "start", tidy(t.start) }, { "end", tidy(t.end) } };
		if (t.solo) j["solo"] = true;
		if (t.type() != TrackType::Sound && t.type() != TrackType::Events && !t.affector())
			j["blend"] = toString(t.blend);
		j.update(trackDetail(t));
		tracks.push_back(std::move(j));
	}
	out["tracks"] = tracks;
	return out;
}

json describeProperty(const Property& p, bool withValue)
{
	json j = { { "id", p.id }, { "label", p.label }, { "kind", kindName(p.kind) } };
	const bool numeric = p.kind == PropKind::Float || p.kind == PropKind::Int || p.kind == PropKind::Uint
		|| p.kind == PropKind::Vec3 || isCurve(p);
	if (numeric && p.min > -1e8f) j["min"] = tidy(p.min);
	if (numeric && p.max < 1e8f) j["max"] = tidy(p.max);
	if (!p.options.empty()) j[p.kind == PropKind::Enum ? "options" : "suggestions"] = p.options;
	if (isCurve(p)) j["over"] = p.normalized ? "life" : "time";
	if (p.isColor) j["color"] = true;
	if (p.isFile) j["file"] = true;
	if (p.readOnly) j["readOnly"] = true;
	if (!withValue || !p.ptr)
		return j;
	switch (p.kind) {
	case PropKind::Float: j["value"] = tidy(getValue(p, 0.f).x); break;
	case PropKind::Int: j["value"] = *static_cast<int*>(p.ptr); break;
	case PropKind::Uint: j["value"] = *static_cast<uint32_t*>(p.ptr); break;
	case PropKind::Bool: j["value"] = getBool(p); break;
	case PropKind::Text:
	case PropKind::Enum: j["value"] = getText(p); break;
	case PropKind::Vec3: j["value"] = components(getValue(p, 0.f), 3); break;
	case PropKind::FloatCurve:
	case PropKind::Vec3Curve:
	case PropKind::ColorCurve: {
		const int n = fx::components(p);
		if (!curveAnimated(p)) {
			j["value"] = components(getValue(p, 0.f), n);
			break;
		}
		json keys = json::array();
		for (size_t i = 0; i < keyCount(p); ++i) {
			glm::vec4 v(0.f);
			for (int c = 0; c < n; ++c) v[c] = keyValue(p, i, c);
			keys.push_back({ tidy(keyTime(p, i)), components(v, n), toString(keyInterp(p, i)) });
		}
		j["value"] = { { "keys", keys } };
		break;
	}
	default: break;
	}
	return j;
}

json describeProperties(Effect& effect, Track* track, bool withValues)
{
	const std::vector<Property> props = track ? trackProperties(*track) : effectProperties(effect);
	json out = json::array();
	for (const Property& p : props)
		if (p.kind != PropKind::Section)
			out.push_back(describeProperty(p, withValues));
	return out;
}

Track* findTrack(Effect& effect, const json& ref, std::string& error)
{
	auto list = [&]() {
		std::string names;
		for (size_t i = 0; i < effect.tracks.size(); ++i)
			names += (i ? ", " : "") + std::to_string(i) + " \"" + effect.tracks[i].name + "\"";
		return names.empty() ? std::string("the effect has no tracks") : "tracks: " + names;
	};
	if (ref.is_number_integer()) {
		const long long i = ref.get<long long>();
		if (i < 0 || i >= static_cast<long long>(effect.tracks.size())) {
			error = "no track " + std::to_string(i) + " (" + list() + ")";
			return nullptr;
		}
		return &effect.tracks[size_t(i)];
	}
	if (!ref.is_string()) {
		error = "a track is its index (from 0), \"#id\" or its name";
		return nullptr;
	}
	const std::string name = ref.get<std::string>();
	const bool digits = !name.empty() && std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isdigit(c); });
	// (more digits than an index or an id has: no such track, said below)
	if (digits && name.size() <= 9)
		return findTrack(effect, json(std::stoll(name)), error);
	if (digits) {
		error = "no track " + name + " (" + list() + ")";
		return nullptr;
	}
	if (name.size() > 1 && name[0] == '#' && std::all_of(name.begin() + 1, name.end(), [](unsigned char c) { return std::isdigit(c); })) {
		Track* t = name.size() <= 10 ? effect.find(uint32_t(std::stoul(name.substr(1)))) : nullptr;
		if (!t) error = "no track with id " + name.substr(1) + " (" + list() + ")";
		return t;
	}
	Track* found = nullptr;
	for (Track& t : effect.tracks) {
		if (t.name != name)
			continue;
		if (found) {
			error = "more than one track is called \"" + name + "\": use its index (" + list() + ")";
			return nullptr;
		}
		found = &t;
	}
	if (!found)
		error = "no track called \"" + name + "\" (" + list() + ")";
	return found;
}

bool setProperty(const Property& p, const json& value, std::string& error)
{
	if (p.readOnly || !p.ptr || p.kind == PropKind::Section) {
		error = p.id + " cannot be set";
		return false;
	}
	glm::vec4 v;
	switch (p.kind) {
	case PropKind::Float:
	case PropKind::Int:
	case PropKind::Uint:
		if (!readComponents(value, 1, v)) {
			error = p.id + " takes a number";
			return false;
		}
		setValue(p, 0.f, v);
		return true;
	case PropKind::Bool:
		if (!value.is_boolean()) {
			error = p.id + " takes true or false";
			return false;
		}
		setBool(p, value.get<bool>());
		return true;
	case PropKind::Text:
		if (!value.is_string()) {
			error = p.id + " takes a string";
			return false;
		}
		setText(p, value.get<std::string>());
		return true;
	case PropKind::Enum: {
		int index = -1;
		if (value.is_number_integer()) {
			index = value.get<int>();
		} else if (value.is_string()) {
			const auto it = std::find(p.options.begin(), p.options.end(), value.get<std::string>());
			if (it != p.options.end()) index = int(it - p.options.begin());
		}
		if (index < 0 || index >= int(p.options.size())) {
			error = p.id + " takes one of:";
			for (const std::string& o : p.options) error += " " + o;
			return false;
		}
		setEnum(p, index);
		return true;
	}
	case PropKind::Vec3:
		if (!readComponents(value, 3, v)) {
			error = p.id + " takes [x, y, z]";
			return false;
		}
		setValue(p, 0.f, v);
		return true;
	case PropKind::FloatCurve:
		if (setCurve(*static_cast<FloatCurve*>(p.ptr), p, 1, value, error)) return true;
		break;
	case PropKind::Vec3Curve:
		if (setCurve(*static_cast<Vec3Curve*>(p.ptr), p, 3, value, error)) return true;
		break;
	case PropKind::ColorCurve:
		if (setCurve(*static_cast<ColorCurve*>(p.ptr), p, 4, value, error)) return true;
		break;
	default: break;
	}
	error = p.id + ": " + error;
	return false;
}

bool setProperty(Effect& effect, Track* track, const std::string& id, const json& value, std::string& error)
{
	const std::vector<Property> props = track ? trackProperties(*track) : effectProperties(effect);
	const Property* p = findProperty(props, id);
	if (!p || p->kind == PropKind::Section) {
		// the nearest ids help more than a bare "no"
		std::string near;
		const std::string tail = id.substr(id.find_last_of('.') == std::string::npos ? 0 : id.find_last_of('.') + 1);
		for (const Property& q : props)
			if (q.kind != PropKind::Section && !tail.empty() && q.id.find(tail) != std::string::npos)
				near += (near.empty() ? "" : ", ") + q.id;
		error = "no property \"" + id + "\" on " + (track ? "track \"" + track->name + "\"" : std::string("the effect"));
		if (!near.empty()) error += " (did you mean: " + near + "?)";
		else error += track ? " (list them with get_properties)" : " (effect properties start with effect., stageN. or paramN.)";
		return false;
	}
	return setProperty(*p, value, error);
}

namespace {

json changedProperties(const json& a, const json& b)
{
	std::map<std::string, json> before, after;
	std::vector<std::string> ids;	// in the order the inspector shows them
	for (const json& p : a) {
		ids.push_back(p["id"]);
		before[ids.back()] = p.value("value", json());
	}
	for (const json& p : b) {
		const std::string id = p["id"];
		if (!before.count(id)) ids.push_back(id);
		after[id] = p.value("value", json());
	}
	json out = json::array();
	for (const std::string& id : ids) {
		const auto l = before.find(id), r = after.find(id);
		const json from = l == before.end() ? json() : l->second, to = r == after.end() ? json() : r->second;
		if (from != to) out.push_back({ { "id", id }, { "a", from }, { "b", to } });
	}
	return out;
}

} // namespace

json difference(const Effect& before, const Effect& after)
{
	Effect a = before, b = after;	// the property lists point into them
	json out = json::object();

	// the stages and parameters are properties too, but by index: one added
	// at the front would read as a change of all of them
	auto own = [](Effect& e) {
		json kept = json::array();
		for (json& p : describeProperties(e, nullptr)) {
			const std::string id = p["id"].get<std::string>();
			if (!id.starts_with("stage") && !id.starts_with("param")) kept.push_back(std::move(p));
		}
		return kept;
	};
	if (json changes = changedProperties(own(a), own(b)); !changes.empty()) out["effect"] = std::move(changes);
	if (a.stages != b.stages) out["stages"] = { { "a", describeEffect(a)["stages"] }, { "b", describeEffect(b)["stages"] } };
	if (a.parameters != b.parameters)
		out["parameters"] = { { "a", describeEffect(a).value("parameters", json::array()) }, { "b", describeEffect(b).value("parameters", json::array()) } };

	std::vector<Track*> partner(a.tracks.size(), nullptr);
	std::set<const Track*> taken;
	auto pair = [&](auto&& same) {
		for (size_t i = 0; i < a.tracks.size(); ++i) {
			if (partner[i]) continue;
			for (Track& t : b.tracks) {
				if (taken.count(&t) || t.type() != a.tracks[i].type() || !same(a.tracks[i], t)) continue;
				partner[i] = &t;
				taken.insert(&t);
				break;
			}
		}
	};
	pair([](const Track& l, const Track& r) { return l.id == r.id && l.name == r.name; });
	pair([](const Track& l, const Track& r) { return l.name == r.name; });
	pair([](const Track& l, const Track& r) { return l.id == r.id; });

	json tracks = json::array(), onlyA = json::array(), onlyB = json::array();
	for (size_t i = 0; i < a.tracks.size(); ++i) {
		if (!partner[i]) {
			onlyA.push_back(a.tracks[i].name);
			continue;
		}
		json row = json::object();
		if (json changes = changedProperties(describeProperties(a, &a.tracks[i]), describeProperties(b, partner[i])); !changes.empty())
			row["changes"] = std::move(changes);
		if (const auto* l = a.tracks[i].as<EventTrackData>(); l && l->events != partner[i]->as<EventTrackData>()->events)
			row["events"] = { { "a", trackDetail(a.tracks[i])["events"] }, { "b", trackDetail(*partner[i])["events"] } };
		if (row.empty()) continue;
		row["track"] = a.tracks[i].name;
		tracks.push_back(std::move(row));
	}
	for (const Track& t : b.tracks)
		if (!taken.count(&t)) onlyB.push_back(t.name);
	if (!tracks.empty()) out["tracks"] = std::move(tracks);
	if (!onlyA.empty()) out["onlyInA"] = std::move(onlyA);
	if (!onlyB.empty()) out["onlyInB"] = std::move(onlyB);
	return out;
}

json schema()
{
	json out;
	Effect e;
	e.addStage(0.f, "stage");
	out["effect"] = describeProperties(e, nullptr, false);
	json tracks = json::object();
	for (int i = 0; i < int(std::size(EnumNames<TrackType>::names)); ++i) {
		const TrackType type = TrackType(i);
		Track& t = e.addTrack(type);
		if (auto* ev = t.as<EventTrackData>(); ev && ev->events.empty())
			ev->events.push_back({});
		tracks[toString(type)] = describeProperties(e, &t, false);
	}
	out["tracks"] = tracks;
	out["trackTypes"] = EnumNames<TrackType>::names;
	out["builtinTextures"] = builtinParticleTextureNames();
	out["values"] = {
		{ "float, int, uint", "a number" },
		{ "bool", "true or false" },
		{ "text", "a string; file names are relative to the effect file" },
		{ "enum", "one of the property's options" },
		{ "vec3", "[x, y, z]" },
		{ "curves", "a constant (number, [x, y, z] or [r, g, b, a]) or {\"keys\": [[time, value, interp], ...]} with interp "
					"step, linear or smooth; \"over\": \"time\" curves run over the track's seconds from its start, "
					"\"life\" curves over a particle's age from 0 (birth) to 1 (death)" },
	};
	out["notes"] = {
		"Property ids are stable: track.* for every track, then emitter.*, baked.*, mesh.*, sound.*, force.*, collider.* by type.",
		"An emitter lists only the shape properties its current emitter.shape reads; set the shape first.",
		"Parameters are the inputs a game sets while the effect plays (power, team colour): effect properties param0.*, param1.*, "
		"with links param0.link0.*. A number link turns the value's place in its range into from..to and multiplies, replaces or "
		"adds to the property.",
		"Stages are effect properties stage0.*, stage1.* ...; events of an event track are event0.*, event1.* ...",
		"Colours may go above 1 (up to 16): additive particles glow by it.",
		"Times are seconds. Track curves use track-local time (0 at the track's start).",
	};
	return out;
}

json validate(const Effect& effect, const std::string& effectPath)
{
	json out = json::array();
	std::set<std::pair<std::string, std::string>> seen;
	auto add = [&](const char* severity, const std::string& message, const Track* t = nullptr) {
		const std::string track = t ? t->name : std::string();
		if (!seen.insert({ track, message }).second)
			return;
		json j = { { "severity", severity }, { "message", message } };
		if (t) {
			j["track"] = t->name;
			j["index"] = effect.indexOf(t->id);
		}
		out.push_back(std::move(j));
	};

	if (!(effect.duration > 0.f))
		add("error", "the effect has no duration");
	if (effect.tracks.empty())
		add("warning", "the effect has no tracks");
	if (!effect.stagesSettled())
		add("warning", "stages are out of order or closer than one frame; the editor would move them");
	for (size_t i = 0; i < effect.stages.size(); ++i)
		if (effect.stages[i].start >= effect.duration)
			add("warning", "stage \"" + effect.stages[i].name + "\" starts at or after the effect's end");

	if (!effect.parameters.empty()) {
		Effect linked = effect;
		Property found;
		std::string why;
		for (const Parameter& p : effect.parameters) {
			if (p.links.empty()) add("warning", "the parameter \"" + p.name + "\" acts on nothing: link it to a property");
			if (p.kind == ParameterKind::Number && !(p.max > p.min)) add("warning", "the parameter \"" + p.name + "\" has no range");
			for (const ParameterLink& l : p.links)
				if (!findLinked(linked, p, l, found, &why)) add("warning", "the parameter \"" + p.name + "\": " + why, effect.find(l.track));
		}
	}

	AssetCache assets;
	assets.setBaseDir(directoryOf(effectPath));
	std::map<std::string, int> names;
	for (const Track& t : effect.tracks) ++names[t.name];
	// properties point into the effect: a copy keeps this function const
	Effect copy = effect;
	for (size_t i = 0; i < effect.tracks.size(); ++i) {
		const Track& t = effect.tracks[i];
		if (names[t.name] > 1)
			add("warning", "more than one track is called \"" + t.name + "\"", &t);
		if (!(t.end > t.start))
			add("error", "the track ends before it starts", &t);
		else if (t.start >= effect.duration)
			add("warning", "the track starts at or after the effect's end, so it never plays", &t);
		if (!t.enabled)
			add("warning", "the track is disabled", &t);
		for (const Property& p : trackProperties(copy.tracks[i])) {
			if (p.kind != PropKind::Text || !p.isFile || p.readOnly)
				continue;
			const std::string file = getText(p);
			if (file.empty() || std::find(p.options.begin(), p.options.end(), file) != p.options.end())
				continue;
			if (!fileExists(assets.resolve(file)))
				add("error", p.id + ": file not found: " + file, &t);
		}
		if (const auto* m = t.as<MeshTrackData>(); m && m->model.empty())
			add("error", "the mesh track has no model", &t);
		if (const auto* s = t.as<SoundTrackData>(); s && s->file.empty())
			add("error", "the sound track has no file", &t);
		if (const auto* d = t.as<DecalTrackData>()) {
			if (!d->lit && (!d->reliefMap.empty() || !d->surfaceMap.empty()))
				add("warning", "the relief and surface maps shade a lit decal, and lit is off", &t);
			if (d->depth > 0.f && d->reliefMap.empty())
				add("warning", "the depth needs a relief map: its alpha holds the heights", &t);
		}
		if (const auto* r = t.as<RibbonTrackData>()) {
			if (r->source.empty()) {
				if (r->particleColor || r->particleSize)
					add("warning", "particleColor and particleSize need a source, and this ribbon follows its own path", &t);
				const bool still = t.transform.position.keys.size() < 2
					&& (r->facing != RibbonFacing::Blade || t.transform.rotation.keys.size() < 2);
				if (still) add("warning", "the ribbon's track does not move, so it only shows when a game moves it: give it position keys or a source", &t);
			} else {
				for (const Track& other : effect.tracks)
					if (other.name == r->source && other.type() == TrackType::Particles) {
						if (!other.enabled) add("warning", "the ribbon's source \"" + r->source + "\" is disabled", &t);
						break;
					}
				if (r->facing == RibbonFacing::Blade)
					add("warning", "a ribbon behind particles has no axis of its own: it faces the camera", &t);
			}
		}
		if (const auto* b = t.as<BakedParticleTrackData>()) {
			if (b->cacheFile.empty()) add("error", "the baked track has no cache: bake it", &t);
			else if (!fileExists(assets.resolve(b->cacheFile))) add("error", "cache file not found: " + b->cacheFile + " (bake it again)", &t);
		}
		if (const auto* ev = t.as<EventTrackData>()) {
			if (ev->events.empty()) add("warning", "the event track has no events", &t);
			for (const EventKey& k : ev->events)
				if (k.time < 0.f || k.time >= t.length())
					add("warning", "event \"" + k.name + "\" is outside the track, so it never fires", &t);
		}
		if (const auto* p = t.as<ParticleTrackData>(); p && p->emitter.shape == EmitterShape::Mesh && p->emitter.shapeMesh.empty())
			add("error", "the mesh-shaped emitter has no mesh to emit from", &t);
	}

	// what the player itself trips over while playing
	const json run = simulate(effect, effectPath, 15);
	for (const json& p : run["problems"]) {
		const int index = p.value("index", -1);
		const Track* t = index >= 0 && index < int(effect.tracks.size()) ? &effect.tracks[size_t(index)] : nullptr;
		bool known = false;
		for (const json& have : out)
			known = known || (have.value("severity", "") == "error" && have.value("index", -2) == index);
		if (!known)
			add("error", p.value("message", "could not play"), t);
	}
	return out;
}

json simulate(const Effect& effect, const std::string& effectPath, int fps)
{
	fps = std::clamp(fps, 5, 240);
	AssetCache assets;
	assets.setBaseDir(directoryOf(effectPath));
	EffectPlayer player;
	player.bind(&effect, &assets, nullptr);
	json events = json::array();
	player.setEventHandler([&](const FiredEvent& e) {
		events.push_back({ { "time", tidy(e.time) }, { "name", e.name }, { "payload", e.payload } });
	});

	const float dt = 1.f / float(fps);
	const int steps = std::max(1, int(std::ceil(double(effect.duration) * fps)));
	const int every = std::max(1, steps / 40);	// about 40 rows, however long the effect
	RenderList list;
	json timeline = json::array();
	size_t peak = 0;
	float peakTime = 0.f;
	std::map<uint32_t, std::string> problems;
	player.play();
	float clock = 0.f;
	for (int i = 0; i < steps; ++i) {
		if (i) {
			player.advanceOnce(dt);
			clock += dt;
		}
		list.clear();
		player.collect(list);
		for (const auto& [id, message] : player.problems()) problems.emplace(id, message);
		const size_t n = player.particleCount();
		if (n > peak) {
			peak = n;
			peakTime = player.time();
		}
		if (i % every == 0 || i == steps - 1) {
			json row = { { "time", tidy(player.time()) }, { "particles", n }, { "meshes", list.meshes.size() },
				{ "decals", list.decals.size() }, { "lights", list.lights.size() } };
			if (const int s = player.stage(); s >= 0) row["stage"] = effect.stages[size_t(s)].name;
			timeline.push_back(std::move(row));
		}
		if (!player.playing())
			break;	// a one-shot effect reached its end
	}
	json out;
	out["duration"] = tidy(effect.duration);
	out["simulated"] = tidy(clock);
	out["maxParticles"] = peak;
	out["maxParticlesAt"] = tidy(peakTime);
	out["timeline"] = timeline;
	out["events"] = events;
	json list2 = json::array();
	for (const auto& [id, message] : problems) {
		const Track* t = effect.find(id);
		list2.push_back({ { "track", t ? t->name : std::string("?") }, { "index", effect.indexOf(id) }, { "message", message } });
	}
	out["problems"] = list2;
	player.bind(nullptr, nullptr, nullptr);
	return out;
}

} // namespace fx::inspect
