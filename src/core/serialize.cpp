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

	void limit(FloatCurve& c, float lo, float hi)
	{
		limit(c.constant, lo, hi);
		for (auto& k : c.keys) limit(k.value, lo, hi);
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
			{ "speed", curve(d.speed) }, { "clipOffset", d.clipOffset }, { "loop", d.loop }, { "emissive", d.emissive },
			{ "unlit", d.unlit }, { "glass", d.glass }, { "frost", d.frost },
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

	json data(const ForceTrackData& d)
	{
		return {
			{ "kind", toString(d.kind) }, { "strength", curve(d.strength) }, { "radius", d.radius },
			{ "falloff", toString(d.falloff) }, { "absorbRadius", d.absorbRadius },
		};
	}
	json data(const ColliderTrackData& d)
	{
		return {
			{ "shape", toString(d.shape) }, { "radius", d.radius }, { "size", value(d.size) }, { "inside", d.inside },
			{ "bounce", d.bounce }, { "friction", d.friction }, { "lifeLoss", d.lifeLoss },
		};
	}

	json data(const DecalTrackData& d)
	{
		return {
			{ "texture", d.texture }, { "size", value(d.size) }, { "tilesX", d.tilesX }, { "tilesY", d.tilesY },
			{ "frame", curve(d.frame) }, { "erosion", curve(d.erosion) }, { "softEdge", d.softEdge }, { "lit", d.lit },
			{ "meshes", d.meshes }, { "maxSlope", d.maxSlope }, { "reliefMap", d.reliefMap }, { "relief", d.relief },
			{ "depth", d.depth }, { "surfaceMap", d.surfaceMap }, { "roughness", d.roughness }, { "glowMap", d.glowMap },
			{ "glow", curve(d.glow) },
		};
	}

	json data(const RibbonTrackData& d)
	{
		return {
			{ "source", d.source }, { "texture", d.texture }, { "trail", d.trail }, { "width", d.width },
			{ "widthOverTrail", curve(d.widthOverTrail) }, { "colorOverTrail", curve(d.colorOverTrail) },
			{ "erosionOverTrail", curve(d.erosionOverTrail) }, { "softEdge", d.softEdge }, { "facing", toString(d.facing) },
			{ "mapping", toString(d.mapping) }, { "tiling", d.tiling }, { "scroll", curve(d.scroll) },
			{ "particleColor", d.particleColor }, { "particleSize", d.particleSize },
		};
	}
	json data(const LightTrackData& d)
	{
		return {
			{ "kind", toString(d.kind) }, { "intensity", curve(d.intensity) }, { "range", curve(d.range) }, { "cone", d.cone },
			{ "softness", d.softness }, { "flicker", d.flicker }, { "flickerSpeed", d.flickerSpeed },
		};
	}

	void readData(const json& j, RibbonTrackData& d)
	{
		get(j, "source", d.source);
		get(j, "texture", d.texture);
		get(j, "trail", d.trail);
		get(j, "width", d.width);
		get(j, "widthOverTrail", d.widthOverTrail);
		get(j, "colorOverTrail", d.colorOverTrail);
		get(j, "erosionOverTrail", d.erosionOverTrail);
		get(j, "softEdge", d.softEdge);
		get(j, "facing", d.facing);
		get(j, "mapping", d.mapping);
		get(j, "tiling", d.tiling);
		get(j, "scroll", d.scroll);
		get(j, "particleColor", d.particleColor);
		get(j, "particleSize", d.particleSize);
		limit(d.trail, kMinTrail, kMaxTrail);
		limit(d.width, 0.f, 100.f);
		limit(d.softEdge, 0.f, 1.f);
		limit(d.tiling, 0.f, 100.f);
		limit(d.widthOverTrail, 0.f, 10.f);
		limit(d.scroll, -100.f, 100.f);
	}
	void readData(const json& j, LightTrackData& d)
	{
		get(j, "kind", d.kind);
		get(j, "intensity", d.intensity);
		get(j, "range", d.range);
		get(j, "cone", d.cone);
		get(j, "softness", d.softness);
		get(j, "flicker", d.flicker);
		get(j, "flickerSpeed", d.flickerSpeed);
		limit(d.intensity, 0.f, 1000.f);
		limit(d.range, 0.01f, 1000.f);
		limit(d.cone, 1.f, 89.f);
		limit(d.softness, 0.f, 1.f);
		limit(d.flicker, 0.f, 1.f);
		limit(d.flickerSpeed, 0.f, 60.f);
	}

	void readData(const json& j, DecalTrackData& d)
	{
		get(j, "texture", d.texture);
		get(j, "size", d.size);
		get(j, "tilesX", d.tilesX);
		get(j, "tilesY", d.tilesY);
		get(j, "frame", d.frame);
		get(j, "erosion", d.erosion);
		get(j, "softEdge", d.softEdge);
		get(j, "lit", d.lit);
		get(j, "meshes", d.meshes);
		get(j, "maxSlope", d.maxSlope);
		get(j, "reliefMap", d.reliefMap);
		get(j, "relief", d.relief);
		get(j, "depth", d.depth);
		get(j, "surfaceMap", d.surfaceMap);
		get(j, "roughness", d.roughness);
		get(j, "glowMap", d.glowMap);
		get(j, "glow", d.glow);
		for (int i = 0; i < 3; ++i) limit(d.size[i], 0.001f, 1000.f);
		d.tilesX = std::clamp(d.tilesX, 1, 64);
		d.tilesY = std::clamp(d.tilesY, 1, 64);
		limit(d.softEdge, 0.f, 1.f);
		limit(d.maxSlope, 0.f, 90.f);
		limit(d.relief, 0.f, 10.f);
		limit(d.depth, 0.f, 10.f);
		limit(d.roughness, 0.f, 1.f);
		limit(d.glow, 0.f, 100.f);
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
		if (auto it = j.find("source"); it != j.end()) {
			fromJson(*it, d.source);
			// An old file: the track's own stretch says how its sprites face.
			if (it->is_object() && !it->contains("orient"))
				d.source.orient = d.stretch > 0.f ? ParticleOrient::Velocity : ParticleOrient::Camera;
		}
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
		get(j, "glass", d.glass);
		get(j, "frost", d.frost);
	}
	void readData(const json& j, SoundTrackData& d)
	{
		get(j, "file", d.file);
		get(j, "volume", d.volume);
		get(j, "pitch", d.pitch);
		get(j, "loop", d.loop);
	}
	void readData(const json& j, ForceTrackData& d)
	{
		get(j, "kind", d.kind);
		get(j, "strength", d.strength);
		get(j, "radius", d.radius);
		get(j, "falloff", d.falloff);
		get(j, "absorbRadius", d.absorbRadius);
		limit(d.radius, 0.f, 1000.f);
		limit(d.absorbRadius, 0.f, 1000.f);
	}
	void readData(const json& j, ColliderTrackData& d)
	{
		get(j, "shape", d.shape);
		get(j, "radius", d.radius);
		get(j, "size", d.size);
		get(j, "inside", d.inside);
		get(j, "bounce", d.bounce);
		get(j, "friction", d.friction);
		get(j, "lifeLoss", d.lifeLoss);
		limit(d.radius, 0.f, 1000.f);
		limit(d.bounce, 0.f, 1.f);
		limit(d.friction, 0.f, 1.f);
		limit(d.lifeLoss, 0.f, 1.f);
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
	json j = {
		{ "rate", curve(p.rate) }, { "rateScale", curve(p.rateScale) }, { "burstCount", p.burstCount },
		{ "burstTime", p.burstTime }, { "burstInterval", p.burstInterval },
		{ "maxParticles", p.maxParticles }, { "seed", p.seed },
		{ "shape", toString(p.shape) }, { "radius", curve(p.radius) }, { "coneAngle", curve(p.coneAngle) },
		{ "arc", curve(p.arc) }, { "boxSize", curve(p.boxSize) }, { "tubeRadius", p.tubeRadius }, { "length", p.length },
		{ "emitFromSurface", p.emitFromSurface }, { "direction", toString(p.direction) }, { "shapeMesh", p.shapeMesh },
		{ "lifeMin", curve(p.lifeMin) }, { "lifeMax", curve(p.lifeMax) },
		{ "speedMin", curve(p.speedMin) }, { "speedMax", curve(p.speedMax) },
		{ "gravity", curve(p.gravity) }, { "drag", curve(p.drag) }, { "turbulence", curve(p.turbulence) },
		{ "speedOverLife", curve(p.speedOverLife) },
		{ "spinMin", p.spinMin }, { "spinMax", p.spinMax }, { "spinOverLife", curve(p.spinOverLife) },
		{ "rotationMin", p.rotationMin }, { "rotationMax", p.rotationMax },
		{ "worldSpace", p.worldSpace }, { "inheritVelocity", p.inheritVelocity },
		{ "forceScale", p.forceScale }, { "collide", p.collide }, { "collisionRadius", p.collisionRadius },
		{ "sizeOverLife", curve(p.sizeOverLife) }, { "sizeRandom", p.sizeRandom }, { "colorOverLife", curve(p.colorOverLife) },
		{ "orient", toString(p.orient) }, { "stretch", p.stretch }, { "texture", p.texture }, { "mesh", p.mesh },
		{ "shading", toString(p.shading) }, { "emissive", p.emissive },
		{ "tilesX", p.tilesX }, { "tilesY", p.tilesY }, { "flipMode", toString(p.flipMode) }, { "flipFps", p.flipFps },
		{ "erosionOverLife", curve(p.erosionOverLife) }, { "softEdge", p.softEdge },
	};
	// Free particles that never were anything else keep their files as they were.
	if (p.solved() || !(p.physics == ParticlePhysics())) {
		const ParticlePhysics& s = p.physics;
		j["simulation"] = toString(p.simulation);
		j["physics"] = { { "radius", s.radius }, { "friction", s.friction }, { "bounce", s.bounce },
			{ "viscosity", s.viscosity }, { "cohesion", s.cohesion }, { "substeps", s.substeps },
			{ "iterations", s.iterations }, { "surface", s.surface }, { "smoothing", s.smoothing } };
	}
	return j;
}

void fromJson(const json& j, EmitterParams& p)
{
	if (!j.is_object()) return;
	// Plain numbers and curves read the same way, so files written before a
	// field became a curve still load.
	get(j, "rate", p.rate);
	get(j, "rateScale", p.rateScale);
	get(j, "burstCount", p.burstCount);
	get(j, "burstTime", p.burstTime);
	get(j, "burstInterval", p.burstInterval);
	get(j, "maxParticles", p.maxParticles);
	get(j, "seed", p.seed);
	get(j, "shape", p.shape);
	get(j, "radius", p.radius);
	get(j, "coneAngle", p.coneAngle);
	get(j, "arc", p.arc);
	get(j, "boxSize", p.boxSize);
	get(j, "tubeRadius", p.tubeRadius);
	get(j, "length", p.length);
	get(j, "emitFromSurface", p.emitFromSurface);
	get(j, "direction", p.direction);
	get(j, "shapeMesh", p.shapeMesh);
	get(j, "lifeMin", p.lifeMin);
	get(j, "lifeMax", p.lifeMax);
	get(j, "speedMin", p.speedMin);
	get(j, "speedMax", p.speedMax);
	get(j, "gravity", p.gravity);
	get(j, "drag", p.drag);
	get(j, "turbulence", p.turbulence);
	get(j, "speedOverLife", p.speedOverLife);
	get(j, "spinMin", p.spinMin);
	get(j, "spinMax", p.spinMax);
	get(j, "rotationMin", p.rotationMin);
	get(j, "rotationMax", p.rotationMax);
	get(j, "spinOverLife", p.spinOverLife);
	get(j, "worldSpace", p.worldSpace);
	get(j, "inheritVelocity", p.inheritVelocity);
	get(j, "forceScale", p.forceScale);
	get(j, "collide", p.collide);
	get(j, "collisionRadius", p.collisionRadius);
	get(j, "simulation", p.simulation);
	if (auto it = j.find("physics"); it != j.end() && it->is_object()) {
		get(*it, "radius", p.physics.radius);
		get(*it, "friction", p.physics.friction);
		get(*it, "bounce", p.physics.bounce);
		get(*it, "viscosity", p.physics.viscosity);
		get(*it, "cohesion", p.physics.cohesion);
		get(*it, "substeps", p.physics.substeps);
		get(*it, "iterations", p.physics.iterations);
		get(*it, "surface", p.physics.surface);
		get(*it, "smoothing", p.physics.smoothing);
	}
	get(j, "sizeOverLife", p.sizeOverLife);
	get(j, "sizeRandom", p.sizeRandom);
	get(j, "colorOverLife", p.colorOverLife);
	get(j, "stretch", p.stretch);
	// Before sprites had an orientation, a stretch meant "along the velocity".
	if (j.contains("orient")) get(j, "orient", p.orient);
	else if (j.contains("stretch")) p.orient = p.stretch > 0.f ? ParticleOrient::Velocity : ParticleOrient::Camera;
	get(j, "texture", p.texture);
	get(j, "mesh", p.mesh);
	get(j, "shading", p.shading);
	get(j, "emissive", p.emissive);
	get(j, "tilesX", p.tilesX);
	get(j, "tilesY", p.tilesY);
	get(j, "flipMode", p.flipMode);
	get(j, "flipFps", p.flipFps);
	get(j, "erosionOverLife", p.erosionOverLife);
	get(j, "softEdge", p.softEdge);
	limit(p.rate, 0.f, 10000.f);
	limit(p.burstCount, 0, 100000);
	limit(p.burstInterval, 0.f, 1000.f);
	limit(p.maxParticles, 0, 200000);
	limit(p.tilesX, 1, 64);
	limit(p.tilesY, 1, 64);
	limit(p.flipFps, 0.f, 240.f);
	limit(p.collisionRadius, 0.f, 1000.f);
	limit(p.physics.radius, 0.001f, 100.f);
	limit(p.physics.friction, 0.f, 2.f);
	limit(p.physics.bounce, 0.f, 1.f);
	limit(p.physics.viscosity, 0.f, 1.f);
	limit(p.physics.cohesion, 0.f, 1.f);
	limit(p.physics.substeps, 1, kMaxPhysicsSubsteps);
	limit(p.physics.iterations, 1, kMaxPhysicsIterations);
	limit(p.physics.smoothing, 0.f, 1.f);
	limit(p.softEdge, 0.f, 1.f);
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
	json out = {
		{ "format", "fxforge.effect" }, { "version", kEffectFormatVersion },
		{ "name", e.name }, { "duration", e.duration }, { "loop", e.loop },
		{ "background", value(e.previewBackground) }, { "nextId", e.nextId }, { "tracks", tracks },
	};
	if (e.loopCrossfade > 0.f) out["loopCrossfade"] = e.loopCrossfade;
	if (e.glow != Glow{})
		out["glow"] = { { "strength", e.glow.strength }, { "threshold", e.glow.threshold }, { "radius", e.glow.radius } };
	if (!e.stages.empty()) {
		json stages = json::array();
		for (const Stage& st : e.stages) {
			json js = { { "name", st.name }, { "start", st.start }, { "loop", st.loop } };
			if (st.crossfade > 0.f) js["crossfade"] = st.crossfade;
			stages.push_back(std::move(js));
		}
		out["stages"] = std::move(stages);
	}
	if (!e.groups.empty()) {
		json groups = json::array();
		for (const TrackGroup& g : e.groups) groups.push_back({ { "name", g.name }, { "tracks", g.tracks } });
		out["groups"] = std::move(groups);
	}
	if (!e.parameters.empty()) {
		json parameters = json::array();
		for (const Parameter& p : e.parameters) {
			const bool number = p.kind == ParameterKind::Number;
			json jp = { { "name", p.name }, { "type", toString(p.kind) } };
			if (number) {
				jp["value"] = p.value;
				jp["min"] = p.min;
				jp["max"] = p.max;
			} else {
				jp["color"] = value(p.color);
			}
			json links = json::array();
			for (const ParameterLink& l : p.links) {
				json jl = { { "track", l.track }, { "property", l.property }, { "mode", toString(l.mode) } };
				if (number) {
					jl["from"] = l.from;
					jl["to"] = l.to;
				}
				links.push_back(std::move(jl));
			}
			jp["links"] = std::move(links);
			parameters.push_back(std::move(jp));
		}
		out["parameters"] = std::move(parameters);
	}
	return out;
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
	get(j, "loopCrossfade", e.loopCrossfade);
	get(j, "background", e.previewBackground);
	limit(e.duration, 0.05f, 600.f);
	limit(e.loopCrossfade, 0.f, 600.f);
	if (auto it = j.find("glow"); it != j.end() && it->is_object()) {
		get(*it, "strength", e.glow.strength);
		get(*it, "threshold", e.glow.threshold);
		get(*it, "radius", e.glow.radius);
		limit(e.glow.strength, 0.f, kMaxGlowStrength);
		limit(e.glow.threshold, 0.f, kMaxGlowThreshold);
		limit(e.glow.radius, 0.f, 1.f);
	}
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
	if (auto it = j.find("stages"); it != j.end() && it->is_array()) {
		for (const json& js : *it) {
			if (!js.is_object()) continue;
			Stage st;
			get(js, "name", st.name);
			get(js, "start", st.start);
			get(js, "loop", st.loop);
			get(js, "crossfade", st.crossfade);
			limit(st.crossfade, 0.f, 600.f);
			e.stages.push_back(std::move(st));
		}
		e.sortStages();
	}
	// Ids that name no track are dropped, and with them groups left empty.
	if (auto it = j.find("groups"); it != j.end() && it->is_array()) {
		for (const json& jg : *it) {
			if (!jg.is_object()) continue;
			TrackGroup g;
			get(jg, "name", g.name);
			if (auto ids = jg.find("tracks"); ids != jg.end() && ids->is_array())
				for (const json& id : *ids)
					if (id.is_number_unsigned() && e.find(id.get<uint32_t>())
						&& std::find(g.tracks.begin(), g.tracks.end(), id.get<uint32_t>()) == g.tracks.end())
						g.tracks.push_back(id.get<uint32_t>());
			if (!g.tracks.empty()) e.groups.push_back(std::move(g));
		}
	}
	// So are links to tracks that are not there.
	if (auto it = j.find("parameters"); it != j.end() && it->is_array()) {
		for (const json& jp : *it) {
			if (!jp.is_object()) continue;
			Parameter p;
			get(jp, "name", p.name);
			get(jp, "type", p.kind);
			get(jp, "min", p.min);
			get(jp, "max", p.max);
			limit(p.min, -1e6f, 1e6f);
			limit(p.max, -1e6f, 1e6f);
			p.value = p.max;
			get(jp, "value", p.value);
			limit(p.value, -1e6f, 1e6f);
			get(jp, "color", p.color);
			for (int c = 0; c < 3; ++c) limit(p.color[c], 0.f, 16.f);
			if (auto links = jp.find("links"); links != jp.end() && links->is_array()) {
				for (const json& jl : *links) {
					if (!jl.is_object()) continue;
					ParameterLink l;
					get(jl, "track", l.track);
					get(jl, "property", l.property);
					get(jl, "mode", l.mode);
					get(jl, "from", l.from);
					get(jl, "to", l.to);
					limit(l.from, -1e6f, 1e6f);
					limit(l.to, -1e6f, 1e6f);
					if (e.find(l.track)) p.links.push_back(std::move(l));
				}
			}
			e.parameters.push_back(std::move(p));
		}
	}
	e.settle();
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
