#include "core/effect.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/euler_angles.hpp>

#include <algorithm>

namespace fx {

namespace {
	template <class E, size_t N>
	bool parseEnum(const std::string& s, E& out, const char* const (&names)[N])
	{
		for (size_t i = 0; i < N; ++i)
			if (s == names[i]) { out = E(i); return true; }
		return false;
	}

	const char* const kBlendNames[] = { "alpha", "additive", "premultiplied", "multiply" };
	const char* const kTrackNames[] = { "particles", "baked", "mesh", "sound", "events" };
	const char* const kShapeNames[] = { "point", "sphere", "cone", "box", "ring" };
	const char* const kInterpNames[] = { "step", "linear", "smooth" };
}

const char* toString(BlendMode m) { return kBlendNames[size_t(m)]; }
const char* toString(TrackType t) { return kTrackNames[size_t(t)]; }
const char* toString(EmitterShape s) { return kShapeNames[size_t(s)]; }
const char* toString(Interp i) { return kInterpNames[size_t(i)]; }
bool parse(const std::string& s, BlendMode& out) { return parseEnum(s, out, kBlendNames); }
bool parse(const std::string& s, TrackType& out) { return parseEnum(s, out, kTrackNames); }
bool parse(const std::string& s, EmitterShape& out) { return parseEnum(s, out, kShapeNames); }
bool parse(const std::string& s, Interp& out) { return parseEnum(s, out, kInterpNames); }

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
	}
	return ParticleTrackData{};
}

Track& Effect::addTrack(TrackType type, const std::string& name)
{
	Track t;
	t.id = nextId++;
	t.name = name.empty() ? std::string(toString(type)) + " " + std::to_string(t.id) : name;
	t.start = 0.f;
	t.end = duration;
	t.data = defaultTrackData(type);
	t.blend = type == TrackType::Mesh ? BlendMode::Alpha : BlendMode::Additive;
	tracks.push_back(std::move(t));
	return tracks.back();
}

Track* Effect::duplicate(uint32_t id)
{
	const int i = indexOf(id);
	if (i < 0) return nullptr;
	Track copy = tracks[size_t(i)];
	copy.id = nextId++;
	copy.name += " copy";
	copy.solo = false;
	tracks.insert(tracks.begin() + i + 1, std::move(copy));
	return &tracks[size_t(i) + 1];
}

bool Effect::remove(uint32_t id)
{
	const int i = indexOf(id);
	if (i < 0) return false;
	tracks.erase(tracks.begin() + i);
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
