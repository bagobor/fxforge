#include "core/edits.h"

#include "core/inspect.h"
#include "core/parameters.h"

#include <algorithm>
#include <cmath>

namespace fx::edit {

namespace {

bool present(const json& from, const char* key)
{
	const auto it = from.find(key);
	return it != from.end() && !it->is_null();
}

/// Leaves `out` alone when the key is missing. JSON has no infinity, but
/// 1e39 turns into one as a float (and would be saved as null).
bool number(const json& from, const char* key, float& out, std::string& error)
{
	if (!present(from, key)) return true;
	const json& v = from[key];
	if (!v.is_number() || !std::isfinite(v.get<float>())) {
		error = std::string("\"") + key + "\" is a number, and not one that large";
		return false;
	}
	out = v.get<float>();
	return true;
}

bool string(const json& from, const char* key, std::string& out, std::string& error)
{
	if (!present(from, key)) return true;
	if (!from[key].is_string()) {
		error = std::string("\"") + key + "\" is text";
		return false;
	}
	out = from[key].get<std::string>();
	return true;
}

bool flag(const json& from, const char* key, bool& out, std::string& error)
{
	if (!present(from, key)) return true;
	if (!from[key].is_boolean()) {
		error = std::string("\"") + key + "\" is true or false";
		return false;
	}
	out = from[key].get<bool>();
	return true;
}

/// "stage 2: " before what is wrong with it.
bool refuse(const char* what, size_t index, std::string& error)
{
	error = std::string(what) + " " + std::to_string(index + 1) + ": " + error;
	return false;
}

} // namespace

Track* addTrack(Effect& effect, const json& from, std::string& error)
{
	std::string typeName, simulationName, name;
	if (!string(from, "type", typeName, error) || !string(from, "simulation", simulationName, error)
		|| !string(from, "name", name, error))
		return nullptr;
	TrackType type;
	if (!parse(typeName, type) || type == TrackType::BakedParticles) {
		error = "type is one of particles, mesh, sound, events, force, collider, decal, ribbon, light";
		return nullptr;
	}
	ParticleSimulation simulation = ParticleSimulation::Free;
	if (present(from, "simulation") && (type != TrackType::Particles || !parse(simulationName, simulation))) {
		error = "simulation is for particles, one of free, dynamic, fluid";
		return nullptr;
	}
	Track& t = simulation == ParticleSimulation::Free ? effect.addTrack(type, name) : effect.addParticles(simulation, name);
	if (!number(from, "start", t.start, error) || !number(from, "end", t.end, error))
		return nullptr;
	t.start = std::max(0.f, t.start);
	if (present(from, "start") && !present(from, "end"))
		t.end = std::max(t.end, t.start + 0.1f);
	if (!(t.end > t.start)) {
		error = "a track ends after it starts";
		return nullptr;
	}
	return &t;
}

Track* duplicateTrack(Effect& effect, uint32_t id, const json& from, std::string& error)
{
	std::string name;
	if (!string(from, "name", name, error))
		return nullptr;
	Track* copy = effect.duplicate(id);
	if (!copy)
		error = "could not copy the track";
	else if (!name.empty())
		copy->name = name;
	return copy;
}

bool moveTrack(Effect& effect, uint32_t id, const json& to, std::string& error)
{
	const int from = effect.indexOf(id);
	const long long last = static_cast<long long>(effect.tracks.size()) - 1;
	if (from < 0 || !to.is_number_integer() || to.get<long long>() < 0 || to.get<long long>() > last) {
		error = "\"to\" goes from 0 to " + std::to_string(last);
		return false;
	}
	Track moved = std::move(effect.tracks[size_t(from)]);
	effect.tracks.erase(effect.tracks.begin() + from);
	effect.tracks.insert(effect.tracks.begin() + to.get<long long>(), std::move(moved));
	return true;
}

bool setStages(Effect& effect, const json& list, std::string& error)
{
	if (!list.is_array()) {
		error = "\"stages\" is needed: a list of { name, start, loop?, crossfade? }";
		return false;
	}
	std::vector<Stage> stages;
	for (const json& s : list) {
		if (!s.is_object() || !present(s, "start")) {
			error = "a stage is { name, start, loop?, crossfade? }";
			return refuse("stage", stages.size(), error);
		}
		Stage st;
		st.name = "stage";
		if (!string(s, "name", st.name, error) || !number(s, "start", st.start, error) || !flag(s, "loop", st.loop, error)
			|| !number(s, "crossfade", st.crossfade, error))
			return refuse("stage", stages.size(), error);
		st.start = std::max(0.f, st.start);
		st.crossfade = std::max(0.f, st.crossfade);
		stages.push_back(std::move(st));
	}
	effect.stages = std::move(stages);
	effect.settle();
	return true;
}

bool setEvents(Track& track, const json& list, std::string& error)
{
	auto* data = track.as<EventTrackData>();
	if (!data) {
		error = "\"" + track.name + "\" is not an event track";
		return false;
	}
	if (!list.is_array()) {
		error = "\"events\" is needed: a list of { time, name, payload? }";
		return false;
	}
	std::vector<EventKey> events;
	for (const json& k : list) {
		if (!k.is_object() || !present(k, "time")) {
			error = "an event is { time, name, payload? }";
			return refuse("event", events.size(), error);
		}
		EventKey key;
		key.name = "event";
		if (!number(k, "time", key.time, error) || !string(k, "name", key.name, error) || !string(k, "payload", key.payload, error))
			return refuse("event", events.size(), error);
		key.time = std::max(0.f, key.time);
		events.push_back(std::move(key));
	}
	std::stable_sort(events.begin(), events.end(), [](const EventKey& a, const EventKey& b) { return a.time < b.time; });
	data->events = std::move(events);
	return true;
}

bool setParameters(Effect& effect, const json& list, std::string& error)
{
	if (!list.is_array()) {
		error = "\"parameters\" is needed: a list of { name, type?, value?, min?, max?, color?, links? }";
		return false;
	}
	std::vector<Parameter> parameters;
	for (const json& jp : list) {
		const size_t at = parameters.size();
		if (!jp.is_object() || !present(jp, "name")) {
			error = "a parameter is { name, type?, value?, min?, max?, color?, links? }";
			return refuse("parameter", at, error);
		}
		Parameter p;
		std::string type = present(jp, "color") ? "color" : "number";
		if (!string(jp, "name", p.name, error) || !string(jp, "type", type, error)
			|| !number(jp, "min", p.min, error) || !number(jp, "max", p.max, error))
			return refuse("parameter", at, error);
		if (p.name.empty() || std::any_of(parameters.begin(), parameters.end(), [&](const Parameter& q) { return q.name == p.name; })) {
			error = "each parameter needs a name of its own";
			return refuse("parameter", at, error);
		}
		if (!parse(type, p.kind)) {
			error = "\"type\" is number or color";
			return refuse("parameter", at, error);
		}
		if (!(p.max > p.min)) {
			error = "\"max\" is above \"min\"";
			return refuse("parameter", at, error);
		}
		p.value = p.max;
		if (!number(jp, "value", p.value, error)) return refuse("parameter", at, error);
		p.value = std::clamp(p.value, p.min, p.max);
		if (present(jp, "color")) {
			const json& c = jp["color"];
			if (!c.is_array() || c.size() < 3 || !c[0].is_number() || !c[1].is_number() || !c[2].is_number()) {
				error = "\"color\" is [r, g, b]";
				return refuse("parameter", at, error);
			}
			for (int i = 0; i < 3; ++i) p.color[i] = std::clamp(c[size_t(i)].get<float>(), 0.f, 16.f);
		}
		if (present(jp, "links") && !jp["links"].is_array()) {
			error = "\"links\" is a list of { track, property, mode?, from?, to? }";
			return refuse("parameter", at, error);
		}
		for (const json& jl : jp.value("links", json::array())) {
			if (!jl.is_object() || !(present(jl, "track") || present(jl, "trackId")) || !present(jl, "property")) {
				error = "a link is { track, property, mode?, from?, to? }";
				return refuse("parameter", at, error);
			}
			ParameterLink l;
			if (present(jl, "trackId")) {
				const json& id = jl["trackId"];
				if (!id.is_number_unsigned() || !effect.find(id.get<uint32_t>())) {
					error = "no track with id " + id.dump();
					return refuse("parameter", at, error);
				}
				l.track = id.get<uint32_t>();
			} else {
				const Track* t = inspect::findTrack(effect, jl["track"], error);
				if (!t) return refuse("parameter", at, error);
				l.track = t->id;
			}
			std::string mode = toString(p.kind == ParameterKind::Color ? LinkMode::Replace : LinkMode::Multiply);
			if (!string(jl, "property", l.property, error) || !string(jl, "mode", mode, error)
				|| !number(jl, "from", l.from, error) || !number(jl, "to", l.to, error))
				return refuse("parameter", at, error);
			if (!parse(mode, l.mode)) {
				error = "\"mode\" is multiply, replace or add";
				return refuse("parameter", at, error);
			}
			Property found;
			if (!findLinked(effect, p, l, found, &error)) return refuse("parameter", at, error);
			p.links.push_back(std::move(l));
		}
		parameters.push_back(std::move(p));
	}
	effect.parameters = std::move(parameters);
	effect.settle();
	return true;
}

} // namespace fx::edit
