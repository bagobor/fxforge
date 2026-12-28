#pragma once

// Dynamic and fluid particles: the ones that act on each other.
//
// The solver is position based. A substep moves every particle by its speed,
// then shifts them until the constraints hold (balls don't overlap, a fluid is
// no denser than at rest, nothing is inside a collider), and takes the new
// speed from how far each one really got. All of it happens in effect space.
//
// ParticleSolver is the reference: bakes, exports, the tools, the web player
// and the tests run it. src/render/shaders/sim.slang is the same solver on the
// GPU for the viewport; change the two together. Sums run in another order
// there, so the two agree on how a pile or a splash behaves, not on where each
// particle ends up.

#include "core/particles.h"

#include <cstdint>
#include <vector>

namespace fx {

namespace solver {
	/// A fluid's particles feel others this many radii away; dynamic ones
	/// this many (past touching, for their stickiness).
	inline constexpr float kFluidReach = 4.f;
	inline constexpr float kDynamicReach = 3.f;

	/// Neighbours are found in a grid that wraps, so there is no edge to
	/// leave: cells this many apart share a slot, and the 27 around a
	/// particle never do.
	inline constexpr uint32_t kGridBitsX = 5, kGridBitsY = 6, kGridBitsZ = 5;
	inline constexpr uint32_t kGridCells = 1u << (kGridBitsX + kGridBitsY + kGridBitsZ);

	/// The kernels, for distances over the reach: density (poly6) and its
	/// slope (spiky), and the density of a cubic lattice two radii apart.
	inline constexpr float kPoly6 = 1.5666814f;
	inline constexpr float kSpiky = 14.323945f;
	inline constexpr float kRestDensity = kPoly6 * 5.15625f;
	/// Softens the density constraint where a particle has few neighbours.
	inline constexpr float kDensitySoftness = 0.25f;

	/// A particle looks at this many others at most, spread over all in reach:
	/// more than fit around it unless a whole crowd is born in one place,
	/// whose pairs would fill the memory. sim.slang has its own limit per cell.
	inline constexpr uint32_t kMaxNeighbours = 256;
	/// Particles this far out (m, on any axis) are gone.
	inline constexpr float kWorldEdge = 1e8f;

	/// The most one iteration moves a particle, over its radius.
	inline constexpr float kMaxCorrection = 0.5f;
	/// The constraints make nothing faster than the fastest particle around it
	/// was, or than this many radii per second: particles born inside each
	/// other ease apart instead of exploding. Pressure comes from gravity, so
	/// a particle may gain this many times its pull on top.
	inline constexpr float kPushSpeed = 20.f;
	inline constexpr float kPressureGain = 4.f;
	/// What pushes a particle this young (seconds) out of others moves it but
	/// hardly speeds it up: an emitter puts them down on top of each other,
	/// and a pour should leave it as a stream.
	inline constexpr float kNewborn = 0.15f;
	/// Jacobi over-relaxation of the averaged contacts.
	inline constexpr float kContactRelax = 1.5f;
	/// Dynamic particles touching something rest below this many radii per second.
	inline constexpr float kSleepSpeed = 0.5f;
	/// Turning slows down with the particle, below this speed (m/s).
	inline constexpr float kSpinSpeed = 0.5f;
	/// Accelerations at cohesion 1, m/s^2 for one neighbour at its strongest.
	inline constexpr float kFluidCohesion = 12.f;
	/// Share of the gap one iteration closes at cohesion 1.
	inline constexpr float kDynamicCohesion = 0.15f;
}

/// What acts on the particles in one step.
struct SolverStep {
	float time = 0.f;				///< track time at its end
	glm::vec3 gravity{ 0.f };
	float turbulence = 0.f;
	float drag = 0.f;				///< per second
	SimEnvironment environment;
	std::vector<Particle> spawns;	///< born after the step moved the others; `slot` says where
	uint32_t slots = 0;				///< every live particle is in a slot below this, spawns included
};

/// The steps of a simulation that runs somewhere else: a ParticleSystem adds
/// them, the renderer takes them.
struct SolverStream {
	std::vector<SolverStep> steps;	///< not taken yet, in order
	bool started = false;			///< some were taken
	/// Set by a renderer that got the stream after its start (another one had
	/// taken steps): the simulation has to start over for it.
	bool restart = false;
};

class ParticleSolver {
public:
	/// Ages, moves and collides the particles for one step of kParticleStep;
	/// removes the dead ones, keeping the order of the rest.
	void step(std::vector<Particle>& particles, const EmitterParams& params, const SolverStep& now);

private:
	/// Vectors with their parts apart, as the loops over four at a time read them.
	struct Vectors {
		std::vector<float> x, y, z;
		void resize(size_t n) { x.resize(n); y.resize(n); z.resize(n); }
		glm::vec3 at(size_t i) const { return { x[i], y[i], z[i] }; }
		void set(size_t i, const glm::vec3& v) { x[i] = v.x; y[i] = v.y; z[i] = v.z; }
	};
	/// The particles in one slot of the grid: m_order[begin] up to `end`.
	struct Cell {
		uint32_t slot = 0, begin = 0, end = 0;
	};

	void sortByCell(float reach);
	void findPairs(float reach);
	template <class F>
	void eachNeighbour(size_t i, F&& f) const;
	/// `last`: also note the fastest particle in reach, which only the last
	/// iteration's places decide.
	void solveFluid(float reach, bool last);
	void solveContacts(const ParticlePhysics& physics, bool last);
	glm::vec3 blendFluid(size_t i, float reach, float viscous, float cohesion) const;
	void keepOut(glm::vec3& p, float radius, const std::vector<CollisionShape>& colliders) const;

	std::vector<glm::vec3> m_free;	///< where nothing but the colliders stops them, in the caller's order
	std::vector<uint32_t> m_cellOf;	///< grid slots, in the caller's order
	std::vector<uint32_t> m_order, m_sorted;

	// from here on in the order of the cells
	Vectors m_pos, m_vel;
	std::vector<glm::vec3> m_prev, m_velBefore, m_shift;
	std::vector<float> m_lambda;
	std::vector<float> m_speed, m_fastest;	///< before the constraints: its own, and the most in reach
	std::vector<uint32_t> m_ids;
	std::vector<Cell> m_cells;		///< the ones with particles
	std::vector<uint32_t> m_cellAt;	///< for every slot, 1 + where it is in m_cells; 0 between calls
	std::vector<uint32_t> m_near;	///< what is around one cell, and where
	std::vector<float> m_nearAt;
	/// The neighbours of each particle this substep, from a multiple of four
	/// and filled up to the next one.
	std::vector<uint32_t> m_pairStart, m_pairEnd, m_pairs;
	std::vector<float> m_slopes;	///< of the density, for each pair: x, y and z of four at a time
};

} // namespace fx
