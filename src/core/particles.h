#pragma once

// CPU particle simulation. It always advances in fixed steps of kParticleStep
// seconds, so the particles at a given time do not depend on the frame rate
// or on how playback reached that time.

#include "core/effect.h"
#include "core/random.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace fx {

inline constexpr float kParticleStep = 1.f / 60.f;
/// Hits slower than this cost no lifetime (unless the loss is all of it), so
/// particles can rest on a floor.
inline constexpr float kImpactSpeed = 0.3f;

struct Particle {
	glm::vec3 pos{ 0.f };	///< world (effect) space if the emitter is world-space, else emitter space
	glm::vec3 vel{ 0.f };
	float age = 0.f;
	float life = 1.f;
	float sizeScale = 1.f;
	float rotation = 0.f;	///< degrees
	float spin = 0.f;		///< degrees per second
	uint32_t id = 0;
	uint32_t slot = 0;		///< its place in a streamed simulation
};

/// What the renderer draws for one particle, in effect space.
struct ParticleVisual {
	glm::vec3 pos{ 0.f };
	float size = 0.f;
	glm::vec4 color{ 1.f };
	glm::vec3 vel{ 0.f };
	float rotation = 0.f;	///< degrees
	uint32_t id = 0;
	float frame = 0.f;		///< atlas tile
	float erosion = 0.f;	///< 0 whole .. 1 dissolved
};

/// Where a particle came from, for a ribbon behind it. In effect space.
struct ParticleTrail {
	uint32_t id = 0;
	float age = 0.f;		///< the particle's, 0 at birth and 1 at death
	float sizeScale = 1.f;
	glm::vec3 head{ 0.f };	///< where it is, or was at its death
	int64_t headStep = 0;	///< the step it was there
	std::vector<std::pair<int64_t, glm::vec3>> points;	///< earlier places by step, the oldest first
};
/// The most particles that leave a trail at once: the first ones born.
inline constexpr size_t kMaxTrails = 4096;

// ---- what acts on particles from outside the emitter -----------------------

/// A force track at one moment, in effect space.
struct ForceField {
	ForceKind kind = ForceKind::Attractor;
	ForceFalloff falloff = ForceFalloff::Linear;
	glm::vec3 pos{ 0.f };
	glm::vec3 axis{ 0.f, 1.f, 0.f };	///< vortex axis / wind direction, unit length
	float strength = 0.f;
	float radius = 0.f;					///< 0 = everywhere
	float absorbRadius = 0.f;

	/// The acceleration at a point.
	glm::vec3 at(const glm::vec3& p) const;
};

/// A collider track at one moment.
struct CollisionShape {
	ColliderShape shape = ColliderShape::Plane;
	glm::mat4 toLocal{ 1.f };			///< effect space -> the collider's space
	float radius = 1.f;
	glm::vec3 half{ 1.f };				///< box half size
	bool inside = false;
	float bounce = 0.45f, friction = 0.2f, lifeLoss = 0.f;

	/// Signed distance from the surface (negative = in the solid part) and
	/// the surface normal there, both in effect space.
	float distance(const glm::vec3& p, glm::vec3& normal) const;
	/// Keeps a ball of `radius` out: moves it to the surface and bounces
	/// its velocity. Returns the speed it hit the surface with (0 when it
	/// was not moving into it); `touched` says whether it reached the surface.
	float collide(glm::vec3& pos, glm::vec3& vel, float radius, bool* touched = nullptr) const;
};

struct SimEnvironment {
	std::vector<ForceField> forces;
	std::vector<CollisionShape> colliders;

	bool empty() const { return forces.empty() && colliders.empty(); }
	void clear()
	{
		forces.clear();
		colliders.clear();
	}
};

/// The force and collider tracks of an effect that are enabled and playing at
/// `effectTime`, placed by their transforms. Solo flags do not matter: a
/// soloed emitter still meets the effect's forces.
void buildEnvironment(const Effect& effect, float effectTime, SimEnvironment& out);

/// Triangles to emit from, with a running sum of their areas for picking one
/// in proportion to its size.
struct EmitSurface {
	struct Triangle {
		glm::vec3 a{ 0.f }, ab{ 0.f }, ac{ 0.f };
		glm::vec3 normal{ 0.f, 1.f, 0.f };
	};
	std::vector<Triangle> triangles;
	std::vector<float> cdf;		///< cdf[i] = area of triangles 0..i over the whole area

	void add(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c);
	/// Call after the last add().
	void finish();
	bool empty() const { return triangles.empty(); }
	/// A point for three random numbers in [0, 1).
	void sample(float pick, float u, float v, glm::vec3& pos, glm::vec3& normal) const;

private:
	std::vector<float> m_areas;
};

class ParticleSolver;
struct SolverStream;

class ParticleSystem {
public:

	/// Clears all particles and restarts the random sequence from the seed.
	/// New particles are numbered from `firstId`.
	void reset(uint32_t seed, uint32_t firstId = 1);

	/// Has dynamic and fluid particles solved elsewhere, from the next reset
	/// on: the system still emits and ages them, but knows no positions, and
	/// writes what happens in every step to stream(). A copy writes to the
	/// same stream until its reset.
	void setStreamed(bool on) { m_streamed = on; }
	const std::shared_ptr<SolverStream>& stream() const { return m_stream; }

	/// The surface the mesh shape emits from; none = the emitter's origin.
	void setEmitSurface(std::shared_ptr<const EmitSurface> surface) { m_surface = std::move(surface); }
	const std::shared_ptr<const EmitSurface>& emitSurface() const { return m_surface; }

	/// Simulates from the current time up to `trackTime` (track-local
	/// seconds) in fixed steps. `emitter(t)` gives the emitter's transform at
	/// a track time, and `environment(t)` the forces and colliders then (a
	/// `const SimEnvironment*`, null for none). Going backwards restarts from
	/// zero.
	template <class EmitterXform, class Environment>
	void simulateTo(const EmitterParams& p, float trackTime, EmitterXform&& emitter, Environment&& environment)
	{
		simulateTo(p, trackTime, emitter, environment, [](float) { return 1.f; });
	}
	/// As above, with `emission(t)` in [0, 1] scaling the rate at a track
	/// time: a loop crossfade fades one lap's emitter out and the next one's
	/// in. Bursts are not scaled: each lap fires its own.
	template <class EmitterXform, class Environment, class Emission>
	void simulateTo(const EmitterParams& p, float trackTime, EmitterXform&& emitter, Environment&& environment,
		Emission&& emission)
	{
		if (goesBack(trackTime)) reset(p.seed);
		while (nextStepTime() <= trackTime + 1e-6f) {
			const float t = nextStepTime();
			step(p, emitter(t), environment(t), emission(t));
		}
	}

	/// Moves the track time to `trackTime` without simulating the gap and
	/// without touching the particles: playback jumped (a looping stage went
	/// round), and what is in the air carries on. Bursts already due by then
	/// count as fired: those before `burstsFrom`, if that is earlier than
	/// `trackTime`, the rest firing from the next step on.
	/// keepMotion: the emitter moves on through the jump (a driven one), so
	/// the next step still sees its motion.
	void jumpTo(const EmitterParams& p, float trackTime, bool keepMotion = false, float burstsFrom = 1e9f);
	/// The emitter jumped elsewhere: the next step sees no emitter motion.
	void forgetMotion() { m_haveLastXform = false; }
	/// With no step of its own to tell the emitter's motion, takes it from
	/// `emitter` a step before the next one, after any restart simulating to
	/// `trackTime` would make: the next step moves on along that path.
	template <class EmitterXform>
	void seedMotion(const EmitterParams& p, float trackTime, EmitterXform&& emitter)
	{
		if (goesBack(trackTime)) reset(p.seed);
		if (m_haveLastXform) return;
		m_lastXform = emitter(nextStepTime() - kParticleStep);
		m_haveLastXform = true;
	}
	template <class EmitterXform>
	void simulateTo(const EmitterParams& p, float trackTime, EmitterXform&& emitter)
	{
		simulateTo(p, trackTime, emitter, [](float) { return static_cast<const SimEnvironment*>(nullptr); });
	}

	/// Particles in effect space, with colour, size, atlas tile and erosion
	/// from the over-life curves; `toEffect` places emitter-space particles.
	void visuals(const EmitterParams& p, const glm::mat4& toEffect, std::vector<ParticleVisual>& out) const;

	/// Takes over another system's particles (which keep their ids); `other`
	/// is left empty. Its emitter stops: only what is in the air moves on.
	/// Past `maxParticles` the ones closest to dying are dropped.
	void absorb(ParticleSystem& other, int maxParticles);

	/// Remembers the last `seconds` of every free particle's way, from the next
	/// reset on; 0 = none. A trail outlives its particle until the end of it
	/// has caught up.
	void setTrail(float seconds) { m_trail = seconds; }
	const std::vector<ParticleTrail>& trails() const { return m_trails; }

	const std::vector<Particle>& particles() const { return m_particles; }
	uint32_t nextId() const { return m_nextId; }
	float time() const { return m_time; }
	uint64_t steps() const { return m_steps; }

private:
	/// Holds only what a step works with, so a copy starts without one.
	struct Solver {
		Solver();
		~Solver();
		Solver(const Solver&);
		Solver& operator=(const Solver&) { return *this; }
		std::unique_ptr<ParticleSolver> made;
	};

	struct Now;	// the track-time curves at one step
	bool goesBack(float trackTime) const { return trackTime < m_time - 1e-6f; }
	float nextStepTime() const { return float(m_steps + 1) * kParticleStep - m_shift; }
	void step(const EmitterParams& p, const glm::mat4& emitter, const SimEnvironment* env, float emission);
	void emit(const EmitterParams& p, const Now& now, const glm::mat4& emitter, const glm::vec3& emitterVel, float frac);

	void recordTrails(const EmitterParams& p, const glm::mat4& emitter);

	std::vector<Particle> m_particles;
	std::vector<ParticleTrail> m_trails;	///< by id
	float m_trail = 0.f;
	std::shared_ptr<const EmitSurface> m_surface;
	Random m_rng;
	float m_time = 0.f;
	float m_emitCarry = 0.f;
	uint64_t m_steps = 0;
	float m_shift = 0.f;	///< steps * kParticleStep - track time, after jumps
	uint32_t m_nextId = 1;
	int m_bursts = 0;
	Solver m_solver;	///< made for the first dynamic or fluid step
	bool m_streamed = false;
	std::shared_ptr<SolverStream> m_stream;
	std::vector<uint32_t> m_freeSlots;
	uint32_t m_slots = 0;
	bool m_haveLastXform = false;
	glm::mat4 m_lastXform{ 1.f };
};

/// The swirl turbulence adds: a smooth, divergence-poor field of the position
/// and time.
glm::vec3 turbulenceField(const glm::vec3& p, float t);

/// A repeatable number in [0, 1) for a particle id and a channel.
float particleRandom(uint32_t id, uint32_t channel = 0);

/// How a mesh particle is turned. Camera: tumbles by `rotationDeg` about an
/// axis of its own. Velocity: its +Y along the velocity, rolled by the
/// rotation. Vertical: upright, its +Y along `up`, turned about it.
/// Horizontal: lying flat, its +Z along `up` and its +Y on the ground plane,
/// turned about `up`; with the world's up and no rotation its +Y is on +X,
/// where a flat sprite's top is.
glm::quat meshParticleRotation(ParticleOrient orient, const glm::vec3& vel, float rotationDeg, uint32_t id,
	const glm::vec3& up);

} // namespace fx
