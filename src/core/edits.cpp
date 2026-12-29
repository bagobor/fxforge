#include "core/edits.h"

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
		error = "type is one of particles, mesh, sound, events, force, collider, decal";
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

} // namespace fx::edit
