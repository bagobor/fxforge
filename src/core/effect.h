#pragma once

// The effect model: an effect is a set of tracks on one timeline.

#include "core/curve.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace fx {

// New values go at the end of each enum: files store the names, but the
// track type is also the index of its data in the TrackData variant.
/// Cutout draws opaque texels only (alpha test) and writes depth.
enum class BlendMode : uint8_t { Alpha, Additive, Premultiplied, Multiply, Screen, Subtract, Cutout };
enum class TrackType : uint8_t { Particles, BakedParticles, Mesh, Sound, Events, Force, Collider, Decal, Ribbon, Light };
/// Mesh emits from the surface of a model.
enum class EmitterShape : uint8_t { Point, Sphere, Cone, Box, Ring, Hemisphere, Line, Torus, Mesh };
/// Where new particles head: as the shape says, away from or towards the
/// emitter's centre, along its +Y, or anywhere.
enum class EmitDirection : uint8_t { Shape, Outward, Inward, Up, Random };
/// How a particle faces. Sprites: towards the camera, along their velocity,
/// flat on the emitter's ground plane, or upright turning to the camera.
/// Mesh particles: tumbling, nose along the velocity, lying flat on the
/// ground plane (front up), or upright; see meshParticleRotation.
enum class ParticleOrient : uint8_t { Camera, Velocity, Horizontal, Vertical };
enum class ParticleShading : uint8_t { Unlit, Lit, Rim };
/// How particles move. Free ones ignore each other. Dynamic ones are solid
/// balls that push each other away and pile up; fluid ones keep the density of
/// a liquid.
enum class ParticleSimulation : uint8_t { Free, Dynamic, Fluid };
/// Which tile of a texture atlas a particle shows.
enum class FlipbookMode : uint8_t { OverLife, Random, Loop };
/// Vortex swirls about the track's Y axis; wind blows along its X axis.
enum class ForceKind : uint8_t { Attractor, Repulser, Vortex, Wind };
enum class ForceFalloff : uint8_t { Constant, Linear, InverseSquare };
enum class ColliderShape : uint8_t { Plane, Sphere, Box };
/// Camera: turned to the viewer. Blade: across the track's own X axis, as a
/// sword's edge sweeps (a particle's ribbon has no such axis and stays Camera).
enum class RibbonFacing : uint8_t { Camera, Blade };
/// What `tiling` counts the texture's repeats over.
enum class RibbonMapping : uint8_t { Stretch, Metres };
enum class LightKind : uint8_t { Point, Spot };

inline constexpr int kBlendModeCount = 7;

/// What a game sets with a parameter.
enum class ParameterKind : uint8_t { Number, Color };

/// What a parameter does to a linked property's authored value.
enum class LinkMode : uint8_t { Multiply, Replace, Add };

const char* toString(BlendMode m);
const char* toString(TrackType t);
const char* toString(EmitterShape s);
const char* toString(EmitDirection d);
const char* toString(ParticleOrient o);
const char* toString(ParticleSimulation s);
const char* toString(ParticleShading s);
const char* toString(FlipbookMode m);
const char* toString(ForceKind k);
const char* toString(ForceFalloff f);
const char* toString(ColliderShape s);
const char* toString(RibbonFacing f);
const char* toString(RibbonMapping m);
const char* toString(LightKind k);
const char* toString(Interp i);
const char* toString(ParameterKind k);
const char* toString(LinkMode m);
bool parse(const std::string& s, BlendMode& out);
bool parse(const std::string& s, TrackType& out);
bool parse(const std::string& s, EmitterShape& out);
bool parse(const std::string& s, EmitDirection& out);
bool parse(const std::string& s, ParticleOrient& out);
bool parse(const std::string& s, ParticleSimulation& out);
bool parse(const std::string& s, ParticleShading& out);
bool parse(const std::string& s, FlipbookMode& out);
bool parse(const std::string& s, ForceKind& out);
bool parse(const std::string& s, ForceFalloff& out);
bool parse(const std::string& s, ColliderShape& out);
bool parse(const std::string& s, RibbonFacing& out);
bool parse(const std::string& s, RibbonMapping& out);
bool parse(const std::string& s, LightKind& out);
bool parse(const std::string& s, Interp& out);
bool parse(const std::string& s, ParameterKind& out);
bool parse(const std::string& s, LinkMode& out);

/// The names files and the inspector use, in enum order.
template <class E> struct EnumNames;
#define FX_ENUM_NAMES(E, ...) \
	template <> struct EnumNames<E> { static constexpr const char* const names[] = { __VA_ARGS__ }; }
FX_ENUM_NAMES(BlendMode, "alpha", "additive", "premultiplied", "multiply", "screen", "subtract", "cutout");
FX_ENUM_NAMES(TrackType, "particles", "baked", "mesh", "sound", "events", "force", "collider", "decal", "ribbon", "light");
FX_ENUM_NAMES(EmitterShape, "point", "sphere", "cone", "box", "ring", "hemisphere", "line", "torus", "mesh");
FX_ENUM_NAMES(EmitDirection, "shape", "outward", "inward", "up", "random");
FX_ENUM_NAMES(ParticleOrient, "camera", "velocity", "horizontal", "vertical");
FX_ENUM_NAMES(ParticleSimulation, "free", "dynamic", "fluid");
FX_ENUM_NAMES(ParticleShading, "unlit", "lit", "rim");
FX_ENUM_NAMES(FlipbookMode, "life", "random", "loop");
FX_ENUM_NAMES(ForceKind, "attractor", "repulser", "vortex", "wind");
FX_ENUM_NAMES(ForceFalloff, "constant", "linear", "inverse");
FX_ENUM_NAMES(ColliderShape, "plane", "sphere", "box");
FX_ENUM_NAMES(RibbonFacing, "camera", "blade");
FX_ENUM_NAMES(RibbonMapping, "stretch", "metres");
FX_ENUM_NAMES(LightKind, "point", "spot");
FX_ENUM_NAMES(Interp, "step", "linear", "smooth");
FX_ENUM_NAMES(ParameterKind, "number", "color");
FX_ENUM_NAMES(LinkMode, "multiply", "replace", "add");
#undef FX_ENUM_NAMES

/// Position, rotation (Euler angles in degrees, as glm::eulerAngleYXZ) and
/// scale, each animated over the track's local time.
struct TransformCurves {
	Vec3Curve position{ glm::vec3(0.f) };
	Vec3Curve rotation{ glm::vec3(0.f) };
	Vec3Curve scale{ glm::vec3(1.f) };

	glm::mat4 eval(float t) const;
	bool operator==(const TransformCurves&) const = default;
};

/// One turn, degrees: the default start-angle range.
inline constexpr float kFullTurnDegrees = 360.f;

/// Everything that drives a particle emitter. Curves marked "track time" run
/// over the track's local seconds; the over-life ones over a particle's
/// normalised age, 0 at birth and 1 at death.
/// What dynamic and fluid particles are made of. They are solved together in
/// effect space, on the GPU in the viewport and on the CPU everywhere else.
struct ParticlePhysics {
	float radius = 0.04f;		///< half the distance they keep from each other
	float friction = 0.4f;		///< dynamic: between particles
	float bounce = 0.1f;		///< dynamic: between particles
	float viscosity = 0.1f;		///< fluid: how quickly neighbours share their speed; 0 water .. 1 honey
	float cohesion = 0.f;		///< pull between near particles: wet sand, or a fluid's surface tension
	int substeps = 2;			///< solver steps in 1/60 s; more = stiffer, and fast particles tunnel less
	int iterations = 4;			///< of the constraints in a substep; more = less squashing
	bool surface = false;		///< fluid: drawn as one smooth body of liquid instead of a sprite each
	float smoothing = 0.5f;		///< of that surface; 0 shows the particles as beads .. 1 a glassy sheet

	bool operator==(const ParticlePhysics&) const = default;
};

/// The most dynamic or fluid particles one emitter keeps, whatever its
/// maxParticles says.
inline constexpr int kMaxPhysicsParticles = 65536;
inline constexpr int kMaxPhysicsSubsteps = 8;
inline constexpr int kMaxPhysicsIterations = 16;

struct EmitterParams {
	// emission
	FloatCurve rate{ 40.f };			///< particles per second, over track time
	FloatCurve rateScale{ 1.f };		///< multiplies the rate, over track time
	int burstCount = 0;					///< particles emitted at once ...
	float burstTime = 0.f;				///< ... at this track time ...
	float burstInterval = 0.f;			///< ... and again every so many seconds; 0 = once
	int maxParticles = 4000;
	uint32_t seed = 1;

	// shape (sizes and angles over track time)
	EmitterShape shape = EmitterShape::Cone;
	FloatCurve radius{ 0.2f };			///< sphere / hemisphere / ring / torus / cone base radius
	FloatCurve coneAngle{ 25.f };		///< degrees from +Y; the ring's upward tilt
	FloatCurve arc{ 360.f };			///< degrees of the circle used by cone, ring, torus and hemisphere
	Vec3Curve boxSize{ glm::vec3(1.f) };
	float tubeRadius = 0.08f;			///< torus: radius of the tube
	float length = 1.f;					///< line: its length along X
	bool emitFromSurface = false;		///< only the shell of the sphere, hemisphere, box and torus
	EmitDirection direction = EmitDirection::Shape;
	std::string shapeMesh;				///< model to emit from, for the mesh shape

	// motion (over track time unless noted)
	FloatCurve lifeMin{ 0.8f }, lifeMax{ 1.6f };
	FloatCurve speedMin{ 1.5f }, speedMax{ 3.f };
	Vec3Curve gravity{ glm::vec3(0.f, -2.f, 0.f) };
	FloatCurve drag{ 0.4f };
	FloatCurve turbulence{ 0.f };		///< strength of a smooth swirl
	FloatCurve speedOverLife{ 1.f };	///< multiplies a particle's speed, over normalised age
	float spinMin = -90.f, spinMax = 90.f;	///< degrees per second
	float rotationMin = 0.f, rotationMax = kFullTurnDegrees;	///< start angle, degrees; 0..0 keeps pixel sprites square
	FloatCurve spinOverLife{ 1.f };		///< multiplies the spin, over normalised age
	bool worldSpace = true;				///< particles stay where they were emitted
	float inheritVelocity = 0.f;		///< share of the emitter's motion

	// forces and colliders (the effect's force and collider tracks)
	float forceScale = 1.f;				///< how strongly force tracks push these particles; 0 = not at all
	bool collide = true;				///< bounce off collider tracks
	float collisionRadius = 0.03f;		///< the particle's size for collisions

	// how they move and act on each other
	ParticleSimulation simulation = ParticleSimulation::Free;
	ParticlePhysics physics;			///< for dynamic and fluid

	// look
	FloatCurve sizeOverLife{ 0.2f };	///< over normalised age
	float sizeRandom = 0.25f;			///< +- share of the size
	ColorCurve colorOverLife{ glm::vec4(1.f) };	///< over normalised age
	ParticleOrient orient = ParticleOrient::Camera;
	float stretch = 0.f;				///< lengthens velocity-oriented sprites with their speed
	std::string texture = "dot";		///< builtin: dot, spark, smoke, ring, star, shard, glow, scorch, puffs, flames, tongues, billow (the last four 4x4 atlases); or a file
	std::string mesh;					///< model drawn for every particle; empty = sprites

	// material
	ParticleShading shading = ParticleShading::Unlit;
	float emissive = 0.f;				///< lit and rim shading: share of the colour that glows by itself
	int tilesX = 1, tilesY = 1;			///< the texture is an atlas of this many tiles
	FlipbookMode flipMode = FlipbookMode::OverLife;
	float flipFps = 12.f;				///< tiles per second in loop mode
	FloatCurve erosionOverLife{ 0.f };	///< dissolves the texture from its faint parts; 0 none, 1 gone; over normalised age
	float softEdge = 0.1f;				///< width of the dissolving edge

	bool solved() const { return simulation != ParticleSimulation::Free; }
	/// Solved particles always live in effect space: they meet each other there.
	bool inEffectSpace() const { return worldSpace || solved(); }
	int particleCap() const { return solved() ? std::min(maxParticles, kMaxPhysicsParticles) : maxParticles; }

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
	float stretch = 0.f;				///< the rest of the look comes from `source`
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
	FloatCurve speed{ 1.f };			///< how fast the clips play, over track time
	float clipOffset = 0.f;				///< seconds into the clips at the track start
	bool loop = true;
	float emissive = 0.f;				///< adds base colour as light
	bool unlit = false;
	/// See-through glass: 0 = solid, 1 = clear. The vsd backend draws it as
	/// refracting glass, glowing by `emissive`; Renderer3D fades the mesh
	/// instead, in alpha blend only (other blend modes ignore it there).
	float glass = 0.f;
	float frost = 0.f;					///< how blurred the view through the glass is, 0..1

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

/// Pushes the particles of every emitter in the effect while its clip plays.
/// The track's transform places it; its weight and fades scale the strength.
struct ForceTrackData {
	ForceKind kind = ForceKind::Attractor;
	FloatCurve strength{ 6.f };			///< acceleration in units/s^2, over track time
	float radius = 3.f;					///< reach; 0 = everywhere
	ForceFalloff falloff = ForceFalloff::Linear;	///< how the push fades with distance
	float absorbRadius = 0.f;			///< particles this close to the centre die

	bool operator==(const ForceTrackData&) const = default;
};

/// A surface particles bounce off while its clip plays, placed by the track's
/// transform: the local XZ plane (solid below), a sphere or a box.
struct ColliderTrackData {
	ColliderShape shape = ColliderShape::Plane;
	float radius = 1.f;					///< sphere
	glm::vec3 size{ 2.f };				///< box
	bool inside = false;				///< keep particles in instead of out (the plane flips)
	float bounce = 0.45f;				///< share of the speed kept along the normal
	float friction = 0.2f;				///< share of the speed lost along the surface
	float lifeLoss = 0.f;				///< share of the lifetime a hit costs; 1 = dies on contact

	bool operator==(const ColliderTrackData&) const = default;
};

/// The tile a decal's `frame` names in an atlas of `tiles`: whole, wrapped
/// round, and inside the atlas whatever the number.
inline int atlasTile(float frame, int tiles)
{
	if (!std::isfinite(frame) || tiles <= 0) return 0;
	// fmod is exact; frame - tiles * floor(frame / tiles) rounds off for large
	// frames and lands outside the atlas.
	const float rest = std::fmod(std::floor(frame), float(tiles));
	return int(rest < 0.f ? rest + float(tiles) : rest);
}

/// A texture projected onto what is under it: the ground and, with `meshes`,
/// the effect's solid meshes. The box is `size`, placed by the track's
/// transform; it projects along its -Y, the texture lying in its XZ plane with
/// the top towards -Z. The track's tint, weight, fades and blend mode apply.
struct DecalTrackData {
	std::string texture = "scorch";		///< builtin (as particles') or a file
	glm::vec3 size{ 2.f, 1.f, 2.f };	///< width, projection depth, height of the picture
	int tilesX = 1, tilesY = 1;			///< the texture is an atlas of this many tiles
	FloatCurve frame{ 0.f };			///< atlas tile, over track time; wraps round
	FloatCurve erosion{ 0.f };			///< dissolves from the faint parts, over track time; 0 none, 1 gone
	float softEdge = 0.1f;				///< width of the dissolving edge
	bool lit = false;					///< shaded by the key light, instead of showing its own colour
	/// Surface maps, on the same tiles as `texture`. All are files, none when
	/// empty. The relief's shading and the surface map need `lit`; depth and
	/// glow do not.
	std::string reliefMap;				///< rgb: normal (+Y to the picture's top, as glTF), a: height, 1 at the surface
	std::string surfaceMap;				///< r: occlusion, g: roughness, b: metal, as glTF; a: what erosion takes last
	std::string glowMap;				///< light added on top, black for none
	float relief = 1.f;					///< how steep the relief map's slopes are
	float depth = 0.f;					///< metres from the relief map's highest to its lowest
	float roughness = 1.f;				///< times the surface map's; under 1 the decal shines
	FloatCurve glow{ 1.f };				///< strength of the glow map, over track time
	bool meshes = true;					///< land on meshes too, not on the ground alone
	float maxSlope = 70.f;				///< degrees a surface may tilt from the box's up and still take it

	bool operator==(const DecalTrackData&) const = default;
};

/// A band drawn along a path: the way this track's transform came, or with
/// `source` the way of each particle of another track. The curves "over the
/// trail" run from 0 at its head to 1 at its end.
struct RibbonTrackData {
	std::string source;					///< a free particle track's name; empty = this track's own path
	std::string texture = "streak";		///< builtin or a file: its width along the trail, its height across
	float trail = 0.5f;					///< seconds of the path the ribbon shows
	float width = 0.2f;					///< metres
	FloatCurve widthOverTrail{ 1.f };
	ColorCurve colorOverTrail{ glm::vec4(1.f) };
	FloatCurve erosionOverTrail{ 0.f };	///< dissolves from the texture's faint parts; 0 none, 1 gone
	float softEdge = 0.1f;				///< width of the dissolving edge
	RibbonFacing facing = RibbonFacing::Camera;
	RibbonMapping mapping = RibbonMapping::Stretch;
	float tiling = 1.f;					///< times the texture repeats, over the trail or in a metre of it
	FloatCurve scroll{ 0.f };			///< textures a second towards the end, over track time
	bool particleColor = false;			///< times the source particle's colour
	bool particleSize = false;			///< times the source particle's size

	bool operator==(const RibbonTrackData&) const = default;
};
inline constexpr float kMinTrail = 0.02f, kMaxTrail = 10.f;

/// Lights the scene around it while its clip plays, without shadows. The
/// track's tint is its colour; its weight and fades scale the brightness.
struct LightTrackData {
	LightKind kind = LightKind::Point;
	FloatCurve intensity{ 2.f };		///< brightness at the lamp, half of it a metre away, over track time
	FloatCurve range{ 5.f };			///< metres it reaches, over track time
	float cone = 35.f;					///< spot: degrees from its middle to its edge; it shines along the track's -Y
	float softness = 0.4f;				///< spot: share of the cone that fades out
	float flicker = 0.f;				///< 0 steady .. 1 down to dark
	float flickerSpeed = 9.f;			///< changes a second

	/// The flicker's share of the brightness at a track time.
	float flickerAt(float local, uint32_t seed) const;

	bool operator==(const LightTrackData&) const = default;
};
/// How many lights a renderer adds up; the brightest ones when there are more.
inline constexpr int kMaxLights = 16;

using TrackData = std::variant<ParticleTrackData, BakedParticleTrackData, MeshTrackData, SoundTrackData, EventTrackData,
	ForceTrackData, ColliderTrackData, DecalTrackData, RibbonTrackData, LightTrackData>;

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

	/// Force and collider tracks act on particles; they draw nothing.
	bool affector() const { return type() == TrackType::Force || type() == TrackType::Collider; }

	template <class T> T* as() { return std::get_if<T>(&data); }
	template <class T> const T* as() const { return std::get_if<T>(&data); }

	bool operator==(const Track&) const = default;
};

/// A named part of the timeline, from `start` to the next stage's start or
/// the effect's end. A looping stage repeats until the player is told to
/// move on (EffectPlayer::nextStage), so one effect can hold, say, a spell's
/// wind-up, its held charge, the release, the flight and the hit.
/// A crossfade overlaps the loop's last seconds with its first: the end
/// fades out as the start fades in, so a lap is that much shorter and joins
/// up without a seam.
/// The shortest a stage can be: one particle step.
inline constexpr float kMinStageLength = 1.f / 60.f;

struct Stage {
	std::string name = "stage";
	float start = 0.f;
	bool loop = false;
	float crossfade = 0.f;	///< seconds the end and start of a lap overlap; 0 = a plain jump

	bool operator==(const Stage&) const = default;
};

/// Tracks picked out under one name, to solo or address together.
struct TrackGroup {
	std::string name;
	std::vector<uint32_t> tracks;	///< ids, each once
	bool operator==(const TrackGroup&) const = default;
};

/// One track property a parameter acts on, for the constant and for every key
/// of a curve. A number goes from `from` at the parameter's min to `to` at its
/// max; a colour acts on the red, green and blue as it is.
struct ParameterLink {
	uint32_t track = 0;
	std::string property;	///< a property id, e.g. "emitter.rate"
	LinkMode mode = LinkMode::Multiply;
	float from = 0.f, to = 1.f;

	bool operator==(const ParameterLink&) const = default;
};

/// A named input a game sets while the effect plays (EffectPlayer::
/// setParameter): a charge's power, a team's colour. `value` or `color` is
/// what it plays with until then.
struct Parameter {
	std::string name = "parameter";
	ParameterKind kind = ParameterKind::Number;
	float value = 1.f, min = 0.f, max = 1.f;
	glm::vec3 color{ 1.f };
	std::vector<ParameterLink> links;

	bool operator==(const Parameter&) const = default;
};

/// Light that spills from the bright parts of the picture. With any strength
/// the effect is drawn in HDR colour, so what overlaps past full brightness
/// keeps adding up and glows the more; the picture then rolls off to what a
/// screen can show. A strength of 0 draws in plain colour, which clips.
struct Glow {
	float strength = 0.f;	///< how much of the glow is added; 0 = off
	float threshold = 0.8f;	///< display brightness from where a part glows; 1 is the screen's white
	float radius = 0.5f;	///< how far it spreads: 0 a tight rim, 1 most of the picture

	bool on() const { return strength > 0.f; }
	bool operator==(const Glow&) const = default;
};
inline constexpr float kMaxGlowStrength = 10.f, kMaxGlowThreshold = 10.f;

struct Effect {
	std::string name = "Untitled";
	float duration = 3.f;
	bool loop = true;
	float loopCrossfade = 0.f;	///< seconds the effect's end overlaps its start when it loops; 0 = start over
	glm::vec3 previewBackground{ 0.07f, 0.075f, 0.09f };
	Glow glow;
	std::vector<Track> tracks;
	std::vector<Stage> stages;	///< in start order; none = one plain timeline
	std::vector<TrackGroup> groups;
	std::vector<Parameter> parameters;
	uint32_t nextId = 1;

	Track* find(uint32_t id);
	const Track* find(uint32_t id) const;
	int indexOf(uint32_t id) const;
	/// Adds a track of the given type with sensible defaults; returns it.
	Track& addTrack(TrackType type, const std::string& name = {});
	/// A particle track set up for a kind of simulation: grains that pile up,
	/// or a pour of liquid. They need a collider track to land on.
	Track& addParticles(ParticleSimulation simulation, const std::string& name = {});
	/// A copy of the track with a new id, inserted after it. Parameters that
	/// act on the track act on the copy too.
	Track* duplicate(uint32_t id);
	bool remove(uint32_t id);
	bool anySolo() const;
	/// Whether the track plays, given enable and solo flags.
	bool audible(const Track& t) const;

	/// The stage playing at a time; -1 before the first or with none.
	int stageAt(float time) const;
	/// Where a stage ends: the next stage's start, or the effect's end.
	float stageEnd(int index) const;
	/// A looping stage's crossfade, at most half the stage; 0 when it does not loop.
	float stageCrossfade(int index) const;
	/// The effect's loop crossfade, at most half the effect; 0 when it does not loop.
	float effectCrossfade() const;
	/// Adds a stage starting at a time (kept in order); returns its index.
	int addStage(float start, const std::string& name = {});
	/// Puts the stages in start order, keeping each inside the effect and at
	/// least kMinStageLength after the one before (as far as they fit), so
	/// every stage can be reached. `follow`, if given, is a stage index that
	/// is updated to where that stage ends up.
	void sortStages(int* follow = nullptr);
	/// Whether sortStages would change nothing.
	bool stagesSettled() const;

	const TrackGroup* findGroup(const std::string& name) const;
	/// Makes or replaces the group of that name. False, changing nothing,
	/// for an empty name, no tracks or an id that is no track.
	bool setGroup(const std::string& name, std::vector<uint32_t> ids, std::string& error);
	bool removeGroup(const std::string& name);

	Parameter* findParameter(const std::string& name);
	const Parameter* findParameter(const std::string& name) const;

	/// Whether the stages are in order, the names of groups and of parameters
	/// distinct, and each parameter's value within its range.
	bool settled() const;
	/// Makes them so; `followStage` as in sortStages.
	void settle(int* followStage = nullptr);

	bool operator==(const Effect&) const = default;
};

/// A new track's data for a type, with defaults that show something.
TrackData defaultTrackData(TrackType type);

} // namespace fx
