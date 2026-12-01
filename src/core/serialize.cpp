#include "core/serialize.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace fx {

using nlohmann::json;

namespace {
	// ---- values -------------------------------------------------------------
	json value(float v) { return v; }
	json value(const glm::vec3& v) { return json::array({ v.x, v.y, v.z }); }
	json value(const glm::vec4& v) { return json::array({ v.x, v.y, v.z, v.w }); }

	bool read(const json& j, float& out)
	{
		if (!j.is_number()) return false;
		out = j.get<float>();
		return true;
	}
	template <int N>
	bool readVec(const json& j, glm::vec<N, float>& out)
	{
		if (!j.is_array() || j.size() < size_t(N)) return false;
		for (int i = 0; i < N; ++i) {
			if (!j[size_t(i)].is_number()) return false;
			out[i] = j[size_t(i)].get<float>();
		}
		return true;
	}
	bool read(const json& j, glm::vec3& out) { return readVec<3>(j, out); }
	bool read(const json& j, glm::vec4& out) { return readVec<4>(j, out); }

	// ---- curves: a plain value when constant, else {value, keys[[t, v, interp]]} --
	template <class T>
	json curve(const Curve<T>& c)
	{
		if (!c.animated()) return value(c.constant);
		json keys = json::array();
		for (const auto& k : c.keys)
			keys.push_back(json::array({ k.time, value(k.value), toString(k.interp) }));
		return json{ { "value", value(c.constant) }, { "keys", keys } };
	}

	template <class T>
	void readCurve(const json& j, Curve<T>& c)
	{
		if (j.is_object()) {
			if (auto it = j.find("value"); it != j.end()) read(*it, c.constant);
			c.keys.clear();
			if (auto it = j.find("keys"); it != j.end() && it->is_array()) {
				for (const json& k : *it) {
					if (!k.is_array() || k.size() < 2 || !k[0].is_number()) continue;
					Key<T> key;
					key.time = k[0].get<float>();
					if (!read(k[1], key.value)) continue;
					if (k.size() > 2 && k[2].is_string()) parse(k[2].get<std::string>(), key.interp);
					c.keys.push_back(key);
				}
				c.sort();
			}
		} else {
			read(j, c.constant);
			c.keys.clear();
		}
	}

	// ---- optional fields ----------------------------------------------------
	// Files may come from anywhere: keep numbers that size work or memory
	// within the ranges the inspector allows. Non-finite values become lo.
	template <class T>
	void limit(T& v, T lo, T hi)
	{
		if constexpr (std::is_floating_point_v<T>) {
			if (!std::isfinite(v)) { v = lo; return; }
		}
		v = std::clamp(v, lo, hi);
	}

	template <class T>
	void get(const json& j, const char* key, T& out)
	{
		auto it = j.find(key);
		if (it == j.end()) return;
		if constexpr (std::is_same_v<T, bool>) {
			if (it->is_boolean()) out = it->get<bool>();
		} else if constexpr (std::is_same_v<T, std::string>) {
			if (it->is_string()) out = it->get<std::string>();
		} else if constexpr (std::is_arithmetic_v<T>) {
			if (it->is_number()) out = it->get<T>();
		} else if constexpr (std::is_same_v<T, glm::vec3> || std::is_same_v<T, glm::vec4>) {
			read(*it, out);
		} else if constexpr (std::is_enum_v<T>) {
			if (it->is_string()) parse(it->get<std::string>(), out);
		} else {
			readCurve(*it, out);
		}
	}

	json transform(const TransformCurves& t)
	{
		return { { "position", curve(t.position) }, { "rotation", curve(t.rotation) }, { "scale", curve(t.scale) } };
	}
	void readTransform(const json& j, TransformCurves& t)
	{
		if (!j.is_object()) return;
		get(j, "position", t.position);
		get(j, "rotation", t.rotation);
		get(j, "scale", t.scale);
	}

	// ---- track data ---------------------------------------------------------
	json data(const ParticleTrackData& d) { return { { "emitter", toJson(d.emitter) } }; }
	json data(const BakedParticleTrackData& d)
	{
		return {
			{ "cache", d.cacheFile }, { "fps", d.fps }, { "texture", d.texture }, { "stretch", d.stretch },
			{ "loopCache", d.loopCache }, { "source", toJson(d.source) }, { "sourceTransform", transform(d.sourceTransform) },
		};
	}
	json data(const MeshTrackData& d)
	{
		return {
			{ "model", d.model }, { "clipA", d.clipA }, { "clipB", d.clipB }, { "clipBlend", curve(d.clipBlend) },
			{ "speed", d.speed }, { "clipOffset", d.clipOffset }, { "loop", d.loop }, { "emissive", d.emissive },
			{ "unlit", d.unlit },
		};
	}
	json data(const SoundTrackData& d)
	{
		return { { "file", d.file }, { "volume", curve(d.volume) }, { "pitch", d.pitch }, { "loop", d.loop } };
	}
	json data(const EventTrackData& d)
	{
		json events = json::array();
		for (const auto& e : d.events)
			events.push_back({ { "time", e.time }, { "name", e.name }, { "payload", e.payload } });
		return { { "events", events } };
	}

	void readData(const json& j, ParticleTrackData& d)
	{
		if (auto it = j.find("emitter"); it != j.end()) fromJson(*it, d.emitter);
	}
	void readData(const json& j, BakedParticleTrackData& d)
	{
		get(j, "cache", d.cacheFile);
		get(j, "fps", d.fps);
		limit(d.fps, 1.f, 240.f);
		get(j, "texture", d.texture);
		get(j, "stretch", d.stretch);
		get(j, "loopCache", d.loopCache);
		if (auto it = j.find("source"); it != j.end()) fromJson(*it, d.source);
		if (auto it = j.find("sourceTransform"); it != j.end()) readTransform(*it, d.sourceTransform);
	}
	void readData(const json& j, MeshTrackData& d)
	{
		get(j, "model", d.model);
		get(j, "clipA", d.clipA);
		get(j, "clipB", d.clipB);
		get(j, "clipBlend", d.clipBlend);
		get(j, "speed", d.speed);
		get(j, "clipOffset", d.clipOffset);
		get(j, "loop", d.loop);
		get(j, "emissive", d.emissive);
		get(j, "unlit", d.unlit);
	}
	void readData(const json& j, SoundTrackData& d)
	{
		get(j, "file", d.file);
		get(j, "volume", d.volume);
		get(j, "pitch", d.pitch);
		get(j, "loop", d.loop);
	}
	void readData(const json& j, EventTrackData& d)
	{
		d.events.clear();
		auto it = j.find("events");
		if (it == j.end() || !it->is_array()) return;
		for (const json& e : *it) {
			if (!e.is_object()) continue;
			EventKey k;
			get(e, "time", k.time);
			get(e, "name", k.name);
			get(e, "payload", k.payload);
			d.events.push_back(k);
		}
		std::stable_sort(d.events.begin(), d.events.end(), [](const EventKey& a, const EventKey& b) { return a.time < b.time; });
	}
}

json toJson(const EmitterParams& p)
{
	return {
		{ "rate", p.rate }, { "rateScale", curve(p.rateScale) }, { "burstCount", p.burstCount }, { "burstTime", p.burstTime },
		{ "maxParticles", p.maxParticles }, { "seed", p.seed },
		{ "shape", toString(p.shape) }, { "radius", p.radius }, { "coneAngle", p.coneAngle }, { "boxSize", value(p.boxSize) },
		{ "emitFromSurface", p.emitFromSurface },
		{ "lifeMin", p.lifeMin }, { "lifeMax", p.lifeMax }, { "speedMin", p.speedMin }, { "speedMax", p.speedMax },
		{ "gravity", value(p.gravity) }, { "drag", p.drag }, { "turbulence", p.turbulence },
		{ "spinMin", p.spinMin }, { "spinMax", p.spinMax }, { "worldSpace", p.worldSpace }, { "inheritVelocity", p.inheritVelocity },
		{ "sizeOverLife", curve(p.sizeOverLife) }, { "sizeRandom", p.sizeRandom }, { "colorOverLife", curve(p.colorOverLife) },
		{ "stretch", p.stretch }, { "texture", p.texture },
	};
}

void fromJson(const json& j, EmitterParams& p)
{
	if (!j.is_object()) return;
	get(j, "rate", p.rate);
	get(j, "rateScale", p.rateScale);
	get(j, "burstCount", p.burstCount);
	get(j, "burstTime", p.burstTime);
	get(j, "maxParticles", p.maxParticles);
	get(j, "seed", p.seed);
	get(j, "shape", p.shape);
	get(j, "radius", p.radius);
	get(j, "coneAngle", p.coneAngle);
	get(j, "boxSize", p.boxSize);
	get(j, "emitFromSurface", p.emitFromSurface);
	get(j, "lifeMin", p.lifeMin);
	get(j, "lifeMax", p.lifeMax);
	get(j, "speedMin", p.speedMin);
	get(j, "speedMax", p.speedMax);
	get(j, "gravity", p.gravity);
	get(j, "drag", p.drag);
	get(j, "turbulence", p.turbulence);
	get(j, "spinMin", p.spinMin);
	get(j, "spinMax", p.spinMax);
	get(j, "worldSpace", p.worldSpace);
	get(j, "inheritVelocity", p.inheritVelocity);
	get(j, "sizeOverLife", p.sizeOverLife);
	get(j, "sizeRandom", p.sizeRandom);
	get(j, "colorOverLife", p.colorOverLife);
	get(j, "stretch", p.stretch);
	get(j, "texture", p.texture);
	limit(p.rate, 0.f, 10000.f);
	limit(p.burstCount, 0, 100000);
	limit(p.maxParticles, 0, 200000);
}

json toJson(const Effect& e)
{
	json tracks = json::array();
	for (const Track& t : e.tracks) {
		json jt = {
			{ "id", t.id }, { "name", t.name }, { "type", toString(t.type()) },
			{ "enabled", t.enabled }, { "solo", t.solo }, { "start", t.start }, { "end", t.end },
			{ "fadeIn", t.fadeIn }, { "fadeOut", t.fadeOut }, { "weight", curve(t.weight) }, { "tint", curve(t.tint) },
			{ "blend", toString(t.blend) }, { "transform", transform(t.transform) },
		};
		jt["data"] = std::visit([](const auto& d) { return data(d); }, t.data);
		tracks.push_back(std::move(jt));
	}
	return {
		{ "format", "fxforge.effect" }, { "version", kEffectFormatVersion },
		{ "name", e.name }, { "duration", e.duration }, { "loop", e.loop },
		{ "background", value(e.previewBackground) }, { "nextId", e.nextId }, { "tracks", tracks },
	};
}

bool fromJson(const json& j, Effect& out, std::string& error)
{
	if (!j.is_object() || j.value("format", std::string()) != "fxforge.effect") {
		error = "not an FX Forge effect";
		return false;
	}
	const int version = j.value("version", 0);
	if (version < 1 || version > kEffectFormatVersion) {
		error = "unsupported effect version " + std::to_string(version);
		return false;
	}
	Effect e;
	get(j, "name", e.name);
	get(j, "duration", e.duration);
	get(j, "loop", e.loop);
	get(j, "background", e.previewBackground);
	limit(e.duration, 0.05f, 600.f);
	uint32_t maxId = 0;
	if (auto it = j.find("tracks"); it != j.end() && it->is_array()) {
		for (const json& jt : *it) {
			if (!jt.is_object()) continue;
			TrackType type;
			if (!parse(jt.value("type", std::string()), type)) continue;	// unknown kinds are skipped
			Track t;
			t.data = defaultTrackData(type);
			get(jt, "id", t.id);
			get(jt, "name", t.name);
			get(jt, "enabled", t.enabled);
			get(jt, "solo", t.solo);
			get(jt, "start", t.start);
			get(jt, "end", t.end);
			get(jt, "fadeIn", t.fadeIn);
			get(jt, "fadeOut", t.fadeOut);
			get(jt, "weight", t.weight);
			get(jt, "tint", t.tint);
			get(jt, "blend", t.blend);
			if (auto tr = jt.find("transform"); tr != jt.end()) readTransform(*tr, t.transform);
			if (auto d = jt.find("data"); d != jt.end() && d->is_object())
				std::visit([&](auto& data) { readData(*d, data); }, t.data);
			limit(t.start, 0.f, 600.f);
			limit(t.end, 0.f, 600.f);
			if (t.end < t.start) std::swap(t.start, t.end);
			maxId = std::max(maxId, t.id);
			e.tracks.push_back(std::move(t));
		}
	}
	// Ids must be unique and non-zero; repair files edited by hand.
	for (size_t i = 0; i < e.tracks.size(); ++i) {
		bool clash = e.tracks[i].id == 0;
		for (size_t k = 0; k < i && !clash; ++k) clash = e.tracks[k].id == e.tracks[i].id;
		if (clash) e.tracks[i].id = ++maxId;
	}
	get(j, "nextId", e.nextId);
	e.nextId = std::max(e.nextId, maxId + 1);
	out = std::move(e);
	return true;
}

std::string saveEffectString(const Effect& effect)
{
	return toJson(effect).dump(2) + "\n";
}

bool loadEffectString(const std::string& text, Effect& effect, std::string& error)
{
	json j = json::parse(text, nullptr, false);
	if (j.is_discarded()) {
		error = "invalid JSON";
		return false;
	}
	return fromJson(j, effect, error);
}

bool saveEffect(const std::string& path, const Effect& effect, std::string& error)
{
	std::ofstream f(path, std::ios::binary);
	if (!f) {
		error = "cannot write " + path;
		return false;
	}
	f << saveEffectString(effect);
	f.close();
	if (!f) {
		error = "failed writing " + path;
		return false;
	}
	return true;
}

bool loadEffect(const std::string& path, Effect& effect, std::string& error)
{
	std::ifstream f(path, std::ios::binary);
	if (!f) {
		error = "cannot open " + path;
		return false;
	}
	std::stringstream ss;
	ss << f.rdbuf();
	if (!loadEffectString(ss.str(), effect, error)) {
		error = path + ": " + error;
		return false;
	}
	return true;
}

} // namespace fx
