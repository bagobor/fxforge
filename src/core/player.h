#pragma once

// Plays an effect: keeps per-track runtime state, moves time, fires events,
// drives sounds and fills render lists for a renderer.

#include "core/assets.h"
#include "core/audio.h"
#include "core/effect.h"
#include "core/parameters.h"
#include "core/particle_solver.h"
#include "core/particles.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fx {

/// One mesh node of a model to draw.
struct MeshNodeDraw {
	int node = -1;
	int mesh = -1;
	glm::mat4 world{ 1.f };
	int jointOffset = -1;	///< into RenderList::joints; -1 = not skinned
	int jointCount = 0;
};

struct MeshDraw {
	uint32_t trackId = 0;
	std::shared_ptr<const Model> model;
	std::vector<MeshNodeDraw> nodes;
	glm::vec4 tint{ 1.f };	///< alpha includes the track envelope
	BlendMode blend = BlendMode::Alpha;
	float emissive = 0.f;
	bool unlit = false;
	float glass = 0.f;		///< MeshTrackData::glass
	float frost = 0.f;		///< MeshTrackData::frost
};

/// Dynamic or fluid particles that the renderer solves itself.
struct StreamedParticles {
	std::shared_ptr<SolverStream> stream;
	EmitterParams emitter;		///< what they are made of and how they look over their life
	glm::mat4 world{ 1.f };		///< from the effect's space, which they are solved in
	size_t count = 0;			///< how many are alive
};

/// The particles of one track, with everything a renderer needs to draw them.
struct ParticleBatch {
	uint32_t trackId = 0;
	std::string texture;
	std::shared_ptr<const Model> mesh;	///< drawn per particle; null = sprites
	BlendMode blend = BlendMode::Additive;
	glm::vec4 tint{ 1.f };	///< alpha includes the track envelope
	ParticleOrient orient = ParticleOrient::Camera;
	float stretch = 0.f;
	glm::vec3 up{ 0.f, 1.f, 0.f };	///< the emitter's +Y, for horizontal and vertical particles
	ParticleShading shading = ParticleShading::Unlit;
	float emissive = 0.f;
	int tilesX = 1, tilesY = 1;
	float softEdge = 0.1f;
	/// One smooth body of liquid, for renderers that can draw it. The others
	/// draw the sprites the rest of this describes.
	bool surface = false;
	float smoothing = 0.f;	///< of the surface, 0..1
	/// The "particles" are points along ribbons, each ribbon's from its head
	/// to its end: `size` is the width there, `rotation` the place in the
	/// texture's width, `vel` the way the path goes, or with `blade` the way
	/// across the band. `frame` is 1 on a ribbon's last point, else 0.
	bool ribbon = false;
	bool blade = false;
	size_t first = 0, count = 0;	///< into RenderList::particles
	/// Set when the renderer has the particles; `count` is then 0.
	std::shared_ptr<const StreamedParticles> streamed;
};

/// A point of a ribbon's path, in effect space.
struct RibbonPoint {
	glm::vec3 pos{ 0.f };
	float age = 0.f;			///< seconds since the head was here
	glm::vec3 side{ 0.f };		///< across a blade; its length scales the width
	glm::vec4 color{ 1.f };
	float size = 1.f;
	uint32_t id = 0;			///< of the particle it follows
	bool start = false;			///< a ribbon's head
};

/// One decal to project.
struct DecalDraw {
	uint32_t trackId = 0;
	std::string texture;
	glm::mat4 world{ 1.f };	///< the unit box (-0.5 .. 0.5) to the world; projects along its -Y
	glm::vec4 color{ 1.f };	///< alpha includes the track envelope
	BlendMode blend = BlendMode::Alpha;
	int tilesX = 1, tilesY = 1;
	float frame = 0.f;		///< a whole tile of the atlas
	float erosion = 0.f;
	float softEdge = 0.1f;
	bool lit = false;
	bool meshes = true;
	float maxSlope = 70.f;	///< degrees
	/// DecalTrackData's surface maps; one that cannot be loaded is empty here.
	std::string reliefMap, surfaceMap, glowMap;
	float relief = 1.f;
	float depth = 0.f;		///< metres
	float roughness = 1.f;
	float glow = 0.f;		///< strength of the glow map now, without the envelope
};

/// One light on the scene now.
struct LightDraw {
	uint32_t trackId = 0;
	glm::vec3 pos{ 0.f };
	float range = 1.f;
	glm::vec3 color{ 0.f };		///< brightness at the lamp, envelope and flicker included; half of it `scale` away
	float scale = 1.f;			///< the length of an effect's metre in the world
	bool spot = false;
	glm::vec3 dir{ 0.f, -1.f, 0.f };	///< a spot's, unit length
	float cosOuter = 0.f, cosInner = 1.f;	///< a spot fades between these
};

/// The lights as fx.slang's camera block takes them.
struct LightBlock {
	glm::vec4 count{ 0.f };	///< x
	/// Position and range; colour and cosInner; direction, `scale` long, and cosOuter.
	glm::vec4 lights[kMaxLights][3]{};
};
LightBlock lightBlock(const std::vector<LightDraw>& lights);

/// Everything to draw for an effect at one time, in the order of its tracks.
struct RenderList {
	std::vector<MeshDraw> meshes;
	std::vector<glm::mat4> joints;
	std::vector<ParticleVisual> particles;
	std::vector<ParticleBatch> batches;
	std::vector<DecalDraw> decals;
	std::vector<LightDraw> lights;	///< the brightest first, kMaxLights at most

	void clear()
	{
		meshes.clear();
		joints.clear();
		particles.clear();
		batches.clear();
		decals.clear();
		lights.clear();
	}
};

/// Grows the box mn..mx to hold everything in a render list; false when the
/// list draws nothing. Start with mn = +big and mx = -big.
bool growBounds(const RenderList& list, glm::vec3& mn, glm::vec3& mx);

struct FiredEvent {
	uint32_t trackId = 0;
	std::string name;
	std::string payload;
	float time = 0.f;	///< effect time of the key
};

/// Whether a sound track plays straight through the seam of a loop from
/// `loopStart` to `loopEnd` (a looping stage or the effect): it loops its file
/// and spans the whole loop, so one voice carries on instead of restarting
/// each lap. Its file's own loop, not the lap, then sets what repeats.
bool soundRunsThroughLoop(const Track& t, float loopStart, float loopEnd);

class EffectPlayer {
public:
	using EventHandler = std::function<void(const FiredEvent&)>;

	EffectPlayer();
	~EffectPlayer();

	/// The effect stays owned by the caller and may be edited between calls.
	void bind(const Effect* effect, AssetCache* assets, AudioEngine* audio = nullptr);
	void setEventHandler(EventHandler h) { m_onEvent = std::move(h); }

	void play();
	void pause();
	void stop();	///< pause and go to 0
	bool playing() const { return m_playing; }

	/// Moves time while playing: fires events crossed and runs sounds. A
	/// looping stage goes round until nextStage(); past the last stage the
	/// effect wraps when it loops, else stops at its end. With a crossfade,
	/// the next lap starts that long before the current one ends and the two
	/// play together: emitters, meshes and sounds of the ending lap fade out
	/// as the new lap's fade in.
	void advance(float dt);
	/// advance(), but a looping stage that has a next stage plays one lap
	/// and moves on: how a recording or a dry run gets through the whole
	/// timeline.
	void advanceOnce(float dt);
	/// Jumps without firing events; sounds stop.
	void seek(float t);
	float time() const { return m_time; }
	/// Whether a loop crossfade is playing now, and the time of the lap
	/// fading in.
	bool crossfading() const { return m_fade.active; }
	float crossfadeTime() const { return m_fade.active ? headTime() : m_time; }

	/// The stage playing now (-1 with none, or before the first).
	int stage() const { return m_effect ? m_effect->stageAt(m_time) : -1; }
	/// Moves on to the start of the next stage at once; the particles in the
	/// air carry on. False when there is no next stage.
	bool nextStage();
	/// Seeks to a stage's start.
	void seekStage(int index);

	/// View-only solo: while the list is not empty, only these tracks show,
	/// over any solo saved in the effect, which stays as it is. A disabled
	/// track stays hidden. Forces and colliders act as before, so soloing
	/// never changes how particles move.
	void setViewSolo(std::vector<uint32_t> ids) { m_viewSolo = std::move(ids); }
	const std::vector<uint32_t>& viewSolo() const { return m_viewSolo; }
	/// Whether a track plays here: the effect's flags, or the view solo.
	bool shown(const Track& t) const;

	/// The effect at the current time. Simulates particles as needed.
	void collect(RenderList& out, const glm::mat4& world = glm::mat4(1.f));

	/// Who solves dynamic and fluid particles.
	enum class Solve {
		Here,		///< on the CPU, as bakes and exports do
		Renderer,	///< whoever gets the RenderList (ParticleBatch::streamed)
		Nobody,		///< they fly as free ones: quick, for measuring an effect
	};
	/// Changing it starts those simulations over.
	void setSolve(Solve s);

	/// Replaces the authored transform (effect space) of `track` and of
	/// tracks named "`track` ..." with the caller's, e.g. a projectile's
	/// flight; call between advance() and collect(). Emitters sweep from the
	/// last drive's place (an even trail); a new drive, a seek, a stop or a
	/// move with no playback since the last collect jumps instead. An X scale
	/// stretches a line emitter into a beam. Forces and colliders keep their
	/// keys. False when no track matches.
	bool drive(const std::string& track, const glm::mat4& transform);
	/// Back to the authored animation.
	void undrive(const std::string& track);
	bool driven(const std::string& track) const;

	/// Sets one of the effect's parameters from now on: a number, kept within
	/// its range, or a colour. Particles in the air carry on, and take what a
	/// parameter does to their force, size and colour at once; while paused a
	/// change shows as if it had been there from the start. False when the
	/// effect has no such parameter. reset() and bind() drop what was set.
	bool setParameter(const std::string& name, float value);
	bool setParameter(const std::string& name, const glm::vec3& color);
	/// Back to the values saved in the effect: one, or all.
	void clearParameter(const std::string& name) { m_live.clear(name); }
	void clearParameters() { m_live.clear(); }
	/// The value playing now; 0 or black when there is no such parameter.
	float parameter(const std::string& name) const;
	glm::vec3 parameterColor(const std::string& name) const;

	/// Every mesh node the effect's enabled mesh tracks can draw, whether or
	/// not they play now: what a renderer can get ready before a track
	/// starts. One MeshDraw per track, fully opaque, every node at the
	/// origin; skinned nodes have a jointOffset of 0 and no joints. Not for
	/// drawing.
	void preloadMeshes(RenderList& out) const;

	/// Drops all per-track state (call after loading another effect).
	void reset();
	/// Live particle count after the last collect.
	size_t particleCount() const { return m_particleCount; }
	/// Errors met while collecting (missing files...), one per track.
	const std::map<uint32_t, std::string>& problems() const { return m_problems; }

private:
	Solve m_solve = Solve::Here;
	struct TrackState;
	TrackState& state(const Track& t);
	void addParticles(RenderList& out, const Track& t, const std::vector<ParticleVisual>& particles,
		const EmitterParams& look, const std::string& texture, float stretch, const glm::vec4& tint, const glm::vec3& up,
		std::shared_ptr<const StreamedParticles> streamed = {});
	/// The way a ribbon's own track came to its place at the effect time `at`;
	/// `fadingIn`: in the lap that a loop crossfade fades in.
	void ownPath(const Track& t, const RibbonTrackData& r, float at, bool fadingIn, std::vector<RibbonPoint>& out) const;
	/// Puts the ribbons through `points` into the list, as the next points of
	/// its last batch or of the one that will hold them.
	void addRibbons(RenderList& out, const RibbonTrackData& r, const std::vector<RibbonPoint>& points, float local,
		const glm::mat4& world, uint32_t id) const;
	void fireEvents(float from, float to);
	void fireLap(float from, float to);
	/// Moves the time; sounds restart where it puts them, except those
	/// that run through the loop from keepStart to keepEnd (when given).
	void jump(float from, float to, float keepStart = 0.f, float keepEnd = -1.f);
	void beginFade(float regionStart, float regionEnd, float length);
	void overlapJump();
	void dropHeads();
	float fadeWeight() const;	///< 0 .. 1 through the crossfade
	float headTime() const;
	void updateSounds();
	/// Stops the voices, except those of sounds that run through the loop
	/// from keepStart to keepEnd (when keepEnd > keepStart).
	void stopSounds(float keepStart = 0.f, float keepEnd = -1.f);

	/// Playback jumped (seek, stop): no trail into the next stretch.
	void jumpDrives();
	/// Driven or authored transform at a track-local time.
	glm::mat4 transformAt(const Track& t, float local) const;

	/// A driven track's transform at the last collect and now.
	struct Drive {
		glm::mat4 from{ 1.f }, to{ 1.f };
		std::string name;	///< the name it was driven by
		bool jump = true;	///< new or seeked: no trail into the next stretch
		/// A ribbon's way here: where it was at each collect, by m_playClock.
		std::vector<std::pair<double, glm::mat4>> past;
	};
	std::map<uint32_t, Drive> m_drives;
	float m_sinceCollect = 0.f;	///< seconds advanced since the last collect
	double m_playClock = 0.0;	///< seconds advanced in all, up to the last collect
	int m_laps = 0;	///< times playback went round the effect without a crossfade since a seek

	const Effect* m_effect = nullptr;
	AssetCache* m_assets = nullptr;
	AudioEngine* m_audio = nullptr;
	std::vector<uint32_t> m_viewSolo;
	EventHandler m_onEvent;
	float m_time = 0.f;
	bool m_playing = false;
	size_t m_particleCount = 0;
	std::map<uint32_t, std::unique_ptr<TrackState>> m_states;
	std::map<uint32_t, std::string> m_problems;
	std::vector<Track> m_affectors;	///< the force and collider tracks the simulations ran with
	LiveEffect m_live;
	/// The force and collider tracks as the parameters had them at the last collect.
	std::vector<Track> m_liveAffectors;
	SimEnvironment m_env;
	/// Recent playback jumps (a looping stage going round, nextStage), which
	/// particle simulations replay so their particles carry on. An overlapped
	/// jump ends a crossfade: the lap that faded in (which started at `head`)
	/// becomes the one playing.
	struct Jump {
		uint64_t serial;
		float from, to;
		float overlap = 0.f;	///< the crossfade's length; 0 = a plain jump
		float head = 0.f;		///< where the faded-in lap started
		uint64_t fade = 0;
	};
	std::vector<Jump> m_jumps;
	uint64_t m_jumpSerial = 0;
	/// A loop crossfade in progress: from `tail` to `end` the lap from `head`
	/// plays too.
	struct Fade {
		bool active = false;
		float tail = 0.f, end = 0.f, head = 0.f, length = 0.f;
		uint64_t id = 0;
	};
	Fade m_fade;
	uint64_t m_fadeSerial = 0;
};

/// Bakes a particle track (or re-bakes a baked one from its source) into
/// `cachePath`, and turns the track into a baked track that plays it.
/// `cacheName` is what the track stores (usually relative to the effect).
/// With `effect`, its force and collider tracks shape the bake as they do the
/// live simulation; `assets` finds the model of a mesh-shaped emitter.
bool bakeTrack(Track& track, const std::string& cachePath, const std::string& cacheName, std::string& error,
	const Effect* effect = nullptr, AssetCache* assets = nullptr);

/// Turns a baked track back into a dynamic one from its source emitter.
bool unbakeTrack(Track& track);

} // namespace fx
