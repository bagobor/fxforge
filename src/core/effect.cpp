#include "core/effect.h"

#include "core/random.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/euler_angles.hpp>

#include <algorithm>
#include <numeric>
#include <iterator>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace fx {

namespace {
	template <class E>
	bool parseEnum(const std::string& s, E& out)
	{
		size_t i = 0;
		for (const char* name : EnumNames<E>::names) {
			if (s == name) { out = E(i); return true; }
			++i;
		}
		return false;
	}

	template <class E>
	const char* enumName(E v)
	{
		const size_t i = size_t(v);
		return i < std::size(EnumNames<E>::names) ? EnumNames<E>::names[i] : "";
	}
}

#define FX_ENUM_IO(E) \
	const char* toString(E v) { return enumName(v); } \
	bool parse(const std::string& s, E& out) { return parseEnum(s, out); }
FX_ENUM_IO(BlendMode)
FX_ENUM_IO(TrackType)
FX_ENUM_IO(EmitterShape)
FX_ENUM_IO(EmitDirection)
FX_ENUM_IO(ParticleOrient)
FX_ENUM_IO(ParticleSimulation)
FX_ENUM_IO(ParticleShading)
FX_ENUM_IO(FlipbookMode)
FX_ENUM_IO(ForceKind)
FX_ENUM_IO(ForceFalloff)
FX_ENUM_IO(ColliderShape)
FX_ENUM_IO(RibbonFacing)
FX_ENUM_IO(RibbonMapping)
FX_ENUM_IO(LightKind)
FX_ENUM_IO(Interp)
FX_ENUM_IO(ParameterKind)
FX_ENUM_IO(LinkMode)
#undef FX_ENUM_IO

glm::mat4 TransformCurves::eval(float t) const
{
	const glm::vec3 p = position.eval(t);
	const glm::vec3 r = glm::radians(rotation.eval(t));
	const glm::vec3 s = scale.eval(t);
	glm::mat4 m = glm::translate(glm::mat4(1.f), p);
	m *= glm::eulerAngleYXZ(r.y, r.x, r.z);
	m = glm::scale(m, s);
	return m;
}

float Track::envelope(float local) const
{
	float e = std::max(0.f, weight.eval(local));
	const float len = length();
	if (fadeIn > 0.f && local < fadeIn)
		e *= std::clamp(local / fadeIn, 0.f, 1.f);
	if (fadeOut > 0.f && local > len - fadeOut)
		e *= std::clamp((len - local) / fadeOut, 0.f, 1.f);
	return e;
}

Track* Effect::find(uint32_t id)
{
	for (auto& t : tracks)
		if (t.id == id) return &t;
	return nullptr;
}

const Track* Effect::find(uint32_t id) const
{
	return const_cast<Effect*>(this)->find(id);
}

int Effect::indexOf(uint32_t id) const
{
	for (size_t i = 0; i < tracks.size(); ++i)
		if (tracks[i].id == id) return int(i);
	return -1;
}

TrackData defaultTrackData(TrackType type)
{
	switch (type) {
	case TrackType::Particles: {
		ParticleTrackData d;
		d.emitter.sizeOverLife.keys = { { 0.f, 0.05f, Interp::Smooth }, { 0.2f, 0.22f, Interp::Smooth }, { 1.f, 0.f, Interp::Linear } };
		d.emitter.colorOverLife.keys = {
			{ 0.f, glm::vec4(1.f, 0.9f, 0.6f, 1.f), Interp::Linear },
			{ 0.5f, glm::vec4(1.f, 0.45f, 0.1f, 0.8f), Interp::Linear },
			{ 1.f, glm::vec4(0.4f, 0.1f, 0.05f, 0.f), Interp::Linear } };
		return d;
	}
	case TrackType::BakedParticles: return BakedParticleTrackData{};
	case TrackType::Mesh: return MeshTrackData{};
	case TrackType::Sound: return SoundTrackData{};
	case TrackType::Events: {
		EventTrackData d;
		d.events.push_back({ 0.f, "start", "" });
		return d;
	}
	case TrackType::Force: return ForceTrackData{};
	case TrackType::Collider: return ColliderTrackData{};
	case TrackType::Decal: return DecalTrackData{};
	case TrackType::Ribbon: {
		RibbonTrackData d;
		d.widthOverTrail.keys = { { 0.f, 1.f, Interp::Linear }, { 1.f, 0.f, Interp::Linear } };
		d.colorOverTrail.keys = {
			{ 0.f, glm::vec4(1.f), Interp::Linear },
			{ 1.f, glm::vec4(1.f, 1.f, 1.f, 0.f), Interp::Linear } };
		return d;
	}
	case TrackType::Light: return LightTrackData{};
	}
	return ParticleTrackData{};
}

float LightTrackData::flickerAt(float local, uint32_t seed) const
{
	if (!(flicker > 0.f)) return 1.f;
	auto noise = [seed](float x, uint32_t channel) {
		const float cell = std::floor(x), f = x - cell;
		auto at = [&](int64_t i) { return Random((uint64_t(seed) << 32) ^ (uint64_t(i) * 2654435761u + channel)).unit(); };
		const float a = at(int64_t(cell)), b = at(int64_t(cell) + 1);
		return a + (b - a) * f * f * (3.f - 2.f * f);
	};
	const float x = std::max(0.f, local) * flickerSpeed;
	return 1.f - std::min(flicker, 1.f) * (0.65f * noise(x, 0) + 0.35f * noise(x * 2.7f, 1));
}

Track& Effect::addTrack(TrackType type, const std::string& name)
{
	Track t;
	t.id = nextId++;
	t.name = name.empty() ? std::string(toString(type)) + " " + std::to_string(t.id) : name;
	t.start = 0.f;
	t.end = duration;
	t.data = defaultTrackData(type);
	t.blend = type == TrackType::Mesh || type == TrackType::Decal ? BlendMode::Alpha : BlendMode::Additive;
	tracks.push_back(std::move(t));
	return tracks.back();
}

Track& Effect::addParticles(ParticleSimulation simulation, const std::string& name)
{
	Track& t = addTrack(TrackType::Particles, name);
	if (simulation == ParticleSimulation::Free) return t;
	if (name.empty()) t.name = std::string(toString(simulation)) + " " + std::to_string(t.id);
	t.blend = BlendMode::Alpha;
	EmitterParams& e = std::get<ParticleTrackData>(t.data).emitter;
	e.simulation = simulation;
	e.gravity = Vec3Curve(glm::vec3(0.f, -9.8f, 0.f));
	e.drag = FloatCurve(0.f);
	e.lifeMin = FloatCurve(4.f);
	e.lifeMax = FloatCurve(5.f);
	e.shading = ParticleShading::Lit;
	if (simulation == ParticleSimulation::Dynamic) {
		e.physics.radius = 0.06f;
		e.rate = FloatCurve(80.f);
		e.radius = FloatCurve(0.25f);
		e.speedMin = FloatCurve(0.5f);
		e.speedMax = FloatCurve(1.5f);
		e.sizeOverLife.keys = { { 0.f, 0.14f }, { 0.9f, 0.14f }, { 1.f, 0.f } };
		e.sizeRandom = 0.1f;
		e.colorOverLife = ColorCurve(glm::vec4(0.95f, 0.6f, 0.25f, 1.f));
	} else {
		// as much as leaves the mouth at this speed, so that it pours and does not burst
		e.physics.radius = 0.035f;
		e.physics.surface = true;
		e.rate = FloatCurve(500.f);
		e.radius = FloatCurve(0.15f);
		e.coneAngle = FloatCurve(3.f);
		e.speedMin = e.speedMax = FloatCurve(2.5f);
		e.sizeOverLife.keys = { { 0.f, 0.13f }, { 0.9f, 0.13f }, { 1.f, 0.f } };
		e.sizeRandom = 0.1f;
		e.colorOverLife = ColorCurve(glm::vec4(0.12f, 0.5f, 0.8f, 0.4f));
	}
	return t;
}

Track* Effect::duplicate(uint32_t id)
{
	const int i = indexOf(id);
	if (i < 0) return nullptr;
	Track copy = tracks[size_t(i)];
	copy.id = nextId++;
	copy.name += " copy";
	copy.solo = false;
	for (Parameter& p : parameters) {
		for (size_t k = 0, n = p.links.size(); k < n; ++k) {
			if (p.links[k].track != id) continue;
			ParameterLink link = p.links[k];
			link.track = copy.id;
			p.links.push_back(std::move(link));
		}
	}
	tracks.insert(tracks.begin() + i + 1, std::move(copy));
	return &tracks[size_t(i) + 1];
}

bool Effect::remove(uint32_t id)
{
	const int i = indexOf(id);
	if (i < 0) return false;
	tracks.erase(tracks.begin() + i);
	for (TrackGroup& g : groups) std::erase(g.tracks, id);
	std::erase_if(groups, [](const TrackGroup& g) { return g.tracks.empty(); });
	for (Parameter& p : parameters) std::erase_if(p.links, [id](const ParameterLink& l) { return l.track == id; });
	return true;
}

const TrackGroup* Effect::findGroup(const std::string& name) const
{
	for (const TrackGroup& g : groups)
		if (g.name == name) return &g;
	return nullptr;
}

bool Effect::setGroup(const std::string& name, std::vector<uint32_t> ids, std::string& error)
{
	if (name.empty()) {
		error = "a group needs a name";
		return false;
	}
	TrackGroup group{ name, {} };
	for (uint32_t id : ids) {
		if (!find(id)) {
			error = "no track with id " + std::to_string(id);
			return false;
		}
		if (std::find(group.tracks.begin(), group.tracks.end(), id) == group.tracks.end())
			group.tracks.push_back(id);
	}
	if (group.tracks.empty()) {
		error = "a group needs at least one track";
		return false;
	}
	for (TrackGroup& g : groups) {
		if (g.name == name) {
			g = std::move(group);
			return true;
		}
	}
	groups.push_back(std::move(group));
	return true;
}

bool Effect::removeGroup(const std::string& name)
{
	return std::erase_if(groups, [&](const TrackGroup& g) { return g.name == name; }) > 0;
}

Parameter* Effect::findParameter(const std::string& name)
{
	for (Parameter& p : parameters)
		if (p.name == name) return &p;
	return nullptr;
}

const Parameter* Effect::findParameter(const std::string& name) const
{
	return const_cast<Effect*>(this)->findParameter(name);
}

namespace {
	template <class T>
	bool namesDistinct(const std::vector<T>& named)
	{
		std::unordered_set<std::string_view> names;
		for (const T& n : named)
			if (n.name.empty() || !names.insert(n.name).second) return false;
		return true;
	}

	// A rename in the inspector may collide: the later one takes a number, so
	// a name always means one group or parameter. Kept near linear, since a
	// file can hold any number of them.
	template <class T>
	void makeNamesDistinct(std::vector<T>& named, const char* unnamed)
	{
		std::unordered_set<std::string> taken;
		std::unordered_map<std::string, int> next;	// the number to try next, per name
		for (T& item : named) {
			const std::string base = item.name.empty() ? unnamed : item.name;
			std::string name = base;
			if (taken.count(name)) {
				int& n = next.try_emplace(base, 2).first->second;
				do name = base + " " + std::to_string(n++);
				while (taken.count(name));
			}
			taken.insert(name);
			item.name = std::move(name);
		}
	}
}

bool Effect::settled() const
{
	if (!stagesSettled() || !namesDistinct(groups) || !namesDistinct(parameters)) return false;
	for (const Parameter& p : parameters)
		if (!(p.min <= p.value && p.value <= p.max)) return false;
	return true;
}

void Effect::settle(int* followStage)
{
	sortStages(followStage);
	makeNamesDistinct(groups, "group");
	makeNamesDistinct(parameters, "parameter");
	for (Parameter& p : parameters) {
		p.max = std::max(p.min, p.max);
		p.value = std::clamp(p.value, p.min, p.max);
	}
}

int Effect::stageAt(float time) const
{
	int found = -1;
	for (size_t i = 0; i < stages.size(); ++i)
		if (stages[i].start <= time) found = int(i);
	return found;
}

float Effect::stageEnd(int index) const
{
	if (index < 0 || index >= int(stages.size())) return duration;
	if (index + 1 < int(stages.size())) return std::min(stages[size_t(index) + 1].start, duration);
	return duration;
}

float Effect::stageCrossfade(int index) const
{
	if (index < 0 || index >= int(stages.size()) || !stages[size_t(index)].loop) return 0.f;
	const float len = stageEnd(index) - stages[size_t(index)].start;
	return std::clamp(stages[size_t(index)].crossfade, 0.f, std::max(0.f, len * 0.5f));
}

float Effect::effectCrossfade() const
{
	return loop ? std::clamp(loopCrossfade, 0.f, std::max(0.f, duration * 0.5f)) : 0.f;
}

int Effect::addStage(float start, const std::string& name)
{
	Stage s;
	s.start = std::clamp(start, 0.f, duration);
	s.name = name.empty() ? "stage " + std::to_string(stages.size() + 1) : name;
	stages.push_back(s);
	int index = int(stages.size()) - 1;
	sortStages(&index);
	return index;
}

void Effect::sortStages(int* follow)
{
	std::vector<size_t> order(stages.size());
	std::iota(order.begin(), order.end(), size_t(0));
	auto clamped = [&](size_t i) { return std::clamp(stages[i].start, 0.f, duration); };
	std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return clamped(a) < clamped(b); });
	std::vector<Stage> sorted;
	sorted.reserve(stages.size());
	int moved = -1;
	for (size_t k = 0; k < order.size(); ++k) {
		sorted.push_back(stages[order[k]]);
		sorted.back().start = clamped(order[k]);
		if (follow && int(order[k]) == *follow) moved = int(k);
	}
	// Pull stages that start together apart: forward from the first, then
	// back from the effect's end for those pushed past it (the last one
	// keeps a step before the end).
	for (size_t i = 1; i < sorted.size(); ++i)
		sorted[i].start = std::max(sorted[i].start, sorted[i - 1].start + kMinStageLength);
	for (size_t i = sorted.size(); i-- > 0;) {
		const float limit = (i + 1 < sorted.size() ? sorted[i + 1].start : duration) - kMinStageLength;
		sorted[i].start = std::max(0.f, std::min(sorted[i].start, limit));
	}
	stages = std::move(sorted);
	if (follow && moved >= 0) *follow = moved;
}

bool Effect::stagesSettled() const
{
	// With a little slack, so float rounding in sortStages never makes it
	// look unsettled again.
	const bool fit = float(stages.size()) * kMinStageLength <= duration;
	const float gap = fit ? kMinStageLength - 1e-4f : 0.f;
	for (size_t i = 0; i < stages.size(); ++i) {
		if (stages[i].start < 0.f || stages[i].start > duration - gap) return false;
		if (i > 0 && stages[i].start - stages[i - 1].start < gap) return false;
	}
	return true;
}

bool Effect::anySolo() const
{
	return std::any_of(tracks.begin(), tracks.end(), [](const Track& t) { return t.solo && t.enabled; });
}

bool Effect::audible(const Track& t) const
{
	if (!t.enabled) return false;
	return !anySolo() || t.solo;
}

} // namespace fx
