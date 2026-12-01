#pragma once

// The effect model: an effect is a set of tracks on one timeline.

#include "core/curve.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace fx {

enum class BlendMode : uint8_t { Alpha, Additive, Premultiplied, Multiply };
enum class TrackType : uint8_t { Particles, BakedParticles, Mesh, Sound, Events };
enum class EmitterShape : uint8_t { Point, Sphere, Cone, Box, Ring };

const char* toString(BlendMode m);
const char* toString(TrackType t);
const char* toString(EmitterShape s);
const char* toString(Interp i);
bool parse(const std::string& s, BlendMode& out);
bool parse(const std::string& s, TrackType& out);
bool parse(const std::string& s, EmitterShape& out);
bool parse(const std::string& s, Interp& out);

/// Position, rotation (Euler angles in degrees, as glm::eulerAngleYXZ) and
/// scale, each animated over the track's local time.
struct TransformCurves {
	Vec3Curve position{ glm::vec3(0.f) };
	Vec3Curve rotation{ glm::vec3(0.f) };
	Vec3Curve scale{ glm::vec3(1.f) };

	glm::mat4 eval(float t) const;
	bool operator==(const TransformCurves&) const = default;
};

/// Everything that drives a particle emitter.
struct EmitterParams {
	// emission
	float rate = 40.f;					///< particles per second
	FloatCurve rateScale{ 1.f };		///< multiplies the rate, over track time
	int burstCount = 0;					///< particles emitted at once ...
	float burstTime = 0.f;				///< ... at this track time
	int maxParticles = 4000;
	uint32_t seed = 1;

	// shape
	EmitterShape shape = EmitterShape::Cone;
	float radius = 0.2f;				///< sphere / ring / cone base radius
	float coneAngle = 25.f;				///< degrees from +Y
	glm::vec3 boxSize{ 1.f };
	bool emitFromSurface = false;		///< sphere: shell only

	// motion
	float lifeMin = 0.8f, lifeMax = 1.6f;
	float speedMin = 1.5f, speedMax = 3.f;
	glm::vec3 gravity{ 0.f, -2.f, 0.f };
	float drag = 0.4f;
	float turbulence = 0.f;				///< strength of a smooth swirl
	float spinMin = -90.f, spinMax = 90.f;	///< degrees per second
	bool worldSpace = true;				///< particles stay where they were emitted
	float inheritVelocity = 0.f;		///< share of the emitter's motion

	// look
	FloatCurve sizeOverLife{ 0.2f };	///< over normalised age
	float sizeRandom = 0.25f;			///< +- share of the size
	ColorCurve colorOverLife{ glm::vec4(1.f) };	///< over normalised age
	float stretch = 0.f;				///< velocity stretch; 0 = round billboards
	std::string texture = "dot";		///< builtin: dot, spark, smoke, ring, star; or a file

	bool operator==(const EmitterParams&) const = default;
};

struct ParticleTrackData {
	EmitterParams emitter;
	bool operator==(const ParticleTrackData&) const = default;
};

struct BakedParticleTrackData {
	std::string cacheFile;				///< .fxbake, relative to the effect
	float fps = 30.f;					///< for a re-bake
	EmitterParams source;				///< the emitter it was baked from
	TransformCurves sourceTransform;	///< ... and that emitter's motion
	std::string texture = "dot";
	float stretch = 0.f;
	bool loopCache = false;				///< repeat the cache over a longer clip

	bool operator==(const BakedParticleTrackData& o) const
	{
		return cacheFile == o.cacheFile && fps == o.fps && source == o.source
			&& sourceTransform == o.sourceTransform && texture == o.texture
			&& stretch == o.stretch && loopCache == o.loopCache;
	}
};

struct MeshTrackData {
	std::string model;					///< .gltf / .glb, relative to the effect
	std::string clipA;					///< animation name; empty = first, "-" = none
	std::string clipB;					///< blended in by clipBlend; empty = none
	FloatCurve clipBlend{ 0.f };		///< 0 = clip A, 1 = clip B
	float speed = 1.f;
	float clipOffset = 0.f;				///< seconds into the clips at the track start
	bool loop = true;
	float emissive = 0.f;				///< adds base colour as light
	bool unlit = false;

	bool operator==(const MeshTrackData&) const = default;
};

struct SoundTrackData {
	std::string file;
	FloatCurve volume{ 1.f };
	float pitch = 1.f;
	bool loop = false;
	bool operator==(const SoundTrackData&) const = default;
};

struct EventKey {
	float time = 0.f;					///< track-local time
	std::string name = "event";
	std::string payload;
	bool operator==(const EventKey&) const = default;
};

struct EventTrackData {
	std::vector<EventKey> events;
	bool operator==(const EventTrackData&) const = default;
};

using TrackData = std::variant<ParticleTrackData, BakedParticleTrackData, MeshTrackData, SoundTrackData, EventTrackData>;

struct Track {
	uint32_t id = 0;
	std::string name;
	bool enabled = true;
	bool solo = false;
	float start = 0.f;
	float end = 2.f;
	float fadeIn = 0.f;
	float fadeOut = 0.f;
	FloatCurve weight{ 1.f };
	ColorCurve tint{ glm::vec4(1.f) };
	BlendMode blend = BlendMode::Additive;
	TransformCurves transform;
	TrackData data;

	TrackType type() const { return TrackType(data.index()); }
	float length() const { return end - start; }
	bool contains(float effectTime) const { return effectTime >= start && effectTime < end; }
	float localTime(float effectTime) const { return effectTime - start; }
	/// Weight times the fade ramps, at track-local time.
	float envelope(float local) const;

	template <class T> T* as() { return std::get_if<T>(&data); }
	template <class T> const T* as() const { return std::get_if<T>(&data); }

	bool operator==(const Track&) const = default;
};

struct Effect {
	std::string name = "Untitled";
	float duration = 3.f;
	bool loop = true;
	glm::vec3 previewBackground{ 0.07f, 0.075f, 0.09f };
	std::vector<Track> tracks;
	uint32_t nextId = 1;

	Track* find(uint32_t id);
	const Track* find(uint32_t id) const;
	int indexOf(uint32_t id) const;
	/// Adds a track of the given type with sensible defaults; returns it.
	Track& addTrack(TrackType type, const std::string& name = {});
	/// A copy of the track with a new id, inserted after it.
	Track* duplicate(uint32_t id);
	bool remove(uint32_t id);
	bool anySolo() const;
	/// Whether the track plays, given enable and solo flags.
	bool audible(const Track& t) const;

	bool operator==(const Effect&) const = default;
};

/// A new track's data for a type, with defaults that show something.
TrackData defaultTrackData(TrackType type);

} // namespace fx
