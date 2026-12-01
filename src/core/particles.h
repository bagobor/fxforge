#pragma once

// CPU particle simulation. It always advances in fixed steps of kParticleStep
// seconds, so the particles at a given time do not depend on the frame rate
// or on how playback reached that time.

#include "core/effect.h"
#include "core/random.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace fx {

inline constexpr float kParticleStep = 1.f / 60.f;

struct Particle {
	glm::vec3 pos{ 0.f };	///< world (effect) space if the emitter is world-space, else emitter space
	glm::vec3 vel{ 0.f };
	float age = 0.f;
	float life = 1.f;
	float sizeScale = 1.f;
	float rotation = 0.f;	///< degrees
	float spin = 0.f;		///< degrees per second
	uint32_t id = 0;
};

/// What the renderer draws for one particle, in effect space.
struct ParticleVisual {
	glm::vec3 pos{ 0.f };
	float size = 0.f;
	glm::vec4 color{ 1.f };
	glm::vec3 vel{ 0.f };
	float rotation = 0.f;	///< degrees
	uint32_t id = 0;
};

class ParticleSystem {
public:
	/// Clears all particles and restarts the random sequence from the seed.
	void reset(uint32_t seed);

	/// Simulates from the current time up to `trackTime` (track-local
	/// seconds) in fixed steps. `emitter(t)` gives the emitter's transform at
	/// a track time. Going backwards restarts from zero.
	template <class EmitterXform>
	void simulateTo(const EmitterParams& p, float trackTime, EmitterXform&& emitter)
	{
		if (trackTime < m_time - 1e-6f) reset(p.seed);
		while (float(m_steps + 1) * kParticleStep <= trackTime + 1e-6f)
			step(p, emitter(float(m_steps + 1) * kParticleStep));
	}

	/// Particles in effect space, with colour and size from the over-life
	/// curves; `toEffect` places emitter-space particles.
	void visuals(const EmitterParams& p, const glm::mat4& toEffect, std::vector<ParticleVisual>& out) const;

	const std::vector<Particle>& particles() const { return m_particles; }
	float time() const { return m_time; }
	uint64_t steps() const { return m_steps; }

private:
	void step(const EmitterParams& p, const glm::mat4& emitter);
	void emit(const EmitterParams& p, const glm::mat4& emitter, const glm::vec3& emitterVel, float frac);

	std::vector<Particle> m_particles;
	Random m_rng;
	float m_time = 0.f;
	float m_emitCarry = 0.f;
	uint64_t m_steps = 0;
	uint32_t m_nextId = 1;
	bool m_burstDone = false;
	bool m_haveLastXform = false;
	glm::mat4 m_lastXform{ 1.f };
};

/// The swirl turbulence adds: a smooth, divergence-poor field of the position
/// and time.
glm::vec3 turbulenceField(const glm::vec3& p, float t);

} // namespace fx
