#include "core/particle_solver.h"
#include "core/four.h"

#include <algorithm>
#include <cmath>

namespace fx {

using namespace solver;

namespace {
	/// Closer than this, over the reach, two particles have no direction between them.
	constexpr float kSamePlace = 1e-6f;

	/// Where the particle is that fills up the fours of neighbours: out of
	/// everyone's reach, and its square still a float.
	constexpr float kFarOff = 1e12f;

	int cellCoord(float v)
	{
		// not std::clamp, which lets a NaN through
		return int(std::floor(v > -1e9f ? (v < 1e9f ? v : 1e9f) : -1e9f));
	}

	uint32_t cellSlot(int x, int y, int z)
	{
		return (uint32_t(x) & ((1u << kGridBitsX) - 1u))
			| (uint32_t(y) & ((1u << kGridBitsY) - 1u)) << kGridBitsX
			| (uint32_t(z) & ((1u << kGridBitsZ) - 1u)) << (kGridBitsX + kGridBitsY);
	}

	/// No for a NaN.
	bool inWorld(const glm::vec3& v)
	{
		return std::abs(v.x) < kWorldEdge && std::abs(v.y) < kWorldEdge && std::abs(v.z) < kWorldEdge;
	}

	/// From b to a; each pair in the same place parts in a direction of its own.
	glm::vec3 awayFrom(const glm::vec3& d, float dist, uint32_t idA, uint32_t idB)
	{
		if (dist > 1e-6f) return d / dist;
		const float k = float((idA + idB) & 1023u);
		const float z = 2.f * glm::fract(k * 0.618034f) - 1.f, r = std::sqrt(std::max(0.f, 1.f - z * z));
		const glm::vec3 dir(r * std::cos(k * 2.399963f), r * std::sin(k * 2.399963f), z);
		return idA < idB ? dir : -dir;
	}
}

// Puts the particles in the order of their cells, so that the ones that touch
// are close in memory too: m_order[i] is the i-th one's place in m_free.
void ParticleSolver::sortByCell(float reach)
{
	const size_t n = m_free.size();
	const float inv = 1.f / reach;
	m_cellOf.resize(n);
	m_order.resize(n);
	m_sorted.resize(n);
	for (size_t i = 0; i < n; ++i) {
		const glm::vec3 p = m_free[i] * inv;
		m_cellOf[i] = cellSlot(cellCoord(p.x), cellCoord(p.y), cellCoord(p.z));
		m_order[i] = uint32_t(i);
	}
	// A radix sort, which leaves particles of one cell in the order they were.
	// The grid has far more cells than there are particles: nothing here or
	// in findPairs() goes over all of them.
	constexpr uint32_t kDigit = 8;
	for (uint32_t shift = 0; (kGridCells - 1u) >> shift; shift += kDigit) {
		uint32_t at[(1u << kDigit) + 1] = {};
		constexpr uint32_t mask = (1u << kDigit) - 1u;
		for (size_t i = 0; i < n; ++i) ++at[(m_cellOf[i] >> shift & mask) + 1];
		for (uint32_t d = 0; d < mask; ++d) at[d + 1] += at[d];
		for (size_t i = 0; i < n; ++i) m_sorted[at[m_cellOf[m_order[i]] >> shift & mask]++] = m_order[i];
		m_order.swap(m_sorted);
	}
}

// The neighbours of each particle, for the iterations to go through.
void ParticleSolver::findPairs(float reach)
{
	const uint32_t n = uint32_t(m_ids.size());
	m_cells.clear();
	m_cellAt.resize(kGridCells, 0u);
	for (uint32_t i = 0; i < n; ++i) {
		const uint32_t slot = m_cellOf[m_order[i]];
		if (m_cells.empty() || m_cells.back().slot != slot) {
			m_cells.push_back({ slot, i, i });
			m_cellAt[slot] = uint32_t(m_cells.size());
		}
		m_cells.back().end = i + 1;
	}

	// Iterations shift the particles a little: keep pairs just out of reach too.
	const float far2 = reach * reach * 1.21f;
	m_pairStart.resize(n + 1);
	m_pairEnd.resize(n);
	uint32_t count = 0;
	for (const Cell& cell : m_cells) {
		// everything in the 27 cells around, side by side
		const int cx = int(cell.slot), cy = int(cell.slot >> kGridBitsX), cz = int(cell.slot >> (kGridBitsX + kGridBitsY));
		m_near.clear();
		for (int z = cz - 1; z <= cz + 1; ++z)
			for (int y = cy - 1; y <= cy + 1; ++y)
				for (int x = cx - 1; x <= cx + 1; ++x) {
					const uint32_t at = m_cellAt[cellSlot(x, y, z)];
					if (at == 0) continue;
					for (uint32_t j = m_cells[at - 1].begin; j < m_cells[at - 1].end; ++j) m_near.push_back(j);
				}
		const size_t near = m_near.size();
		m_nearAt.resize(near * 4);
		float* const x = m_nearAt.data(), * const y = x + near, * const z = y + near, * const d2 = z + near;
		for (size_t k = 0; k < near; ++k) {
			x[k] = m_pos.x[m_near[k]];
			y[k] = m_pos.y[m_near[k]];
			z[k] = m_pos.z[m_near[k]];
		}
		for (uint32_t i = cell.begin; i < cell.end; ++i) {
			const glm::vec3 p = m_pos.at(i);
			for (size_t k = 0; k < near; ++k) {
				const float dx = p.x - x[k], dy = p.y - y[k], dz = p.z - z[k];
				d2[k] = dx * dx + dy * dy + dz * dz;
			}
			m_pairStart[i] = count;
			if (m_pairs.size() < count + near + 4) m_pairs.resize((count + near + 4) * 2);
			// Written every time and kept if near: which ones are is anyone's
			// guess, and wrong guesses cost more than the writes.
			uint32_t* const pairs = m_pairs.data();
			for (size_t k = 0; k < near; ++k) {
				pairs[count] = m_near[k];
				count += uint32_t(d2[k] < far2) & uint32_t(m_near[k] != i);
			}
			if (const uint32_t start = m_pairStart[i], found = count - start; found > kMaxNeighbours) {
				for (uint32_t k = 0; k < kMaxNeighbours; ++k) pairs[start + k] = pairs[start + uint32_t(uint64_t(k) * found / kMaxNeighbours)];
				count = start + kMaxNeighbours;
			}
			m_pairEnd[i] = count;
			while (count % 4 != 0) pairs[count++] = n;	// full fours, with the one that is far from all
		}
	}
	m_pairStart[n] = count;
	for (const Cell& cell : m_cells) m_cellAt[cell.slot] = 0;
}

template <class F>
void ParticleSolver::eachNeighbour(size_t i, F&& f) const
{
	for (uint32_t k = m_pairStart[i]; k < m_pairEnd[i]; ++k) f(size_t(m_pairs[k]));
}

// Position based fluids (Macklin and Mueller 2013), in units of the reach. Only
// crowding is corrected: a fluid may be thinner than at rest, as spray is.
void ParticleSolver::solveFluid(float reach, bool last)
{
	const Four inv(1.f / reach), one(1.f), none(0.f);
	const size_t n = m_ids.size();
	m_slopes.resize(size_t(m_pairStart[n]) * 3);
	for (size_t i = 0; i < n; ++i) {
		const Four x(m_pos.x[i]), y(m_pos.y[i]), z(m_pos.z[i]);
		Four crowd(0.f), ownX(0.f), ownY(0.f), ownZ(0.f), slopes(0.f), fastest(m_speed[i]);
		for (uint32_t k = m_pairStart[i]; k < m_pairStart[i + 1]; k += 4) {
			const uint32_t* at = &m_pairs[k];
			const Four dx = (x - Four::pick(m_pos.x.data(), at)) * inv;
			const Four dy = (y - Four::pick(m_pos.y.data(), at)) * inv;
			const Four dz = (z - Four::pick(m_pos.z.data(), at)) * inv;
			const Four q2 = dx * dx + dy * dy + dz * dz, q = sqrt(q2);
			// zero from the reach on
			const Four a = max(one - q2, none), b = max(one - q, none);
			crowd = crowd + a * a * a;
			const Four push = b * b * Four(-kSpiky / kRestDensity);
			const Four over = push / max(q, Four(kSamePlace));
			Four gx = dx * over, gy = dy * over, gz = dz * over;
			if (!(q.least() > kSamePlace)) {
				for (int l = 0; l < 4; ++l) {
					if (q[l] > kSamePlace || at[l] == n) continue;
					const glm::vec3 g = awayFrom(glm::vec3(0.f), 0.f, m_ids[i], m_ids[at[l]]) * push[l];
					gx.set(l, g.x);
					gy.set(l, g.y);
					gz.set(l, g.z);
				}
			}
			ownX = ownX + gx;
			ownY = ownY + gy;
			ownZ = ownZ + gz;
			slopes = slopes + gx * gx + gy * gy + gz * gz;
			float* const g = &m_slopes[size_t(k) * 3];
			gx.store(g);
			gy.store(g + 4);
			gz.store(g + 8);
			if (last) fastest = max(fastest, whereLess(q2, one, Four::pick(m_speed.data(), at)));
		}
		const glm::vec3 own(ownX.sum(), ownY.sum(), ownZ.sum());
		const float density = kPoly6 * (1.f + crowd.sum());	// with itself
		const float crowded = std::max(0.f, density / kRestDensity - 1.f);
		m_lambda[i] = -crowded / (slopes.sum() + glm::dot(own, own) + kDensitySoftness);
		if (last) m_fastest[i] = fastest.most();
	}
	m_lambda[n] = 0.f;
	for (size_t i = 0; i < n; ++i) {
		const Four lambda(m_lambda[i]);
		Four sx(0.f), sy(0.f), sz(0.f);
		for (uint32_t k = m_pairStart[i]; k < m_pairStart[i + 1]; k += 4) {
			const Four both = lambda + Four::pick(m_lambda.data(), &m_pairs[k]);
			const float* const g = &m_slopes[size_t(k) * 3];
			sx = sx + Four::load(g) * both;
			sy = sy + Four::load(g + 4) * both;
			sz = sz + Four::load(g + 8) * both;
		}
		m_shift[i] = glm::vec3(sx.sum(), sy.sum(), sz.sum()) * reach;
	}
}

// Viscosity and surface tension: what a particle's neighbours add to its speed.
glm::vec3 ParticleSolver::blendFluid(size_t i, float reach, float viscous, float cohesion) const
{
	const Four inv(1.f / reach), one(1.f), none(0.f);
	const Four x(m_pos.x[i]), y(m_pos.y[i]), z(m_pos.z[i]), vx(m_vel.x[i]), vy(m_vel.y[i]), vz(m_vel.z[i]);
	Four sx(0.f), sy(0.f), sz(0.f);
	for (uint32_t k = m_pairStart[i]; k < m_pairStart[i + 1]; k += 4) {
		const uint32_t* at = &m_pairs[k];
		const Four dx = (x - Four::pick(m_pos.x.data(), at)) * inv;
		const Four dy = (y - Four::pick(m_pos.y.data(), at)) * inv;
		const Four dz = (z - Four::pick(m_pos.z.data(), at)) * inv;
		const Four q2 = dx * dx + dy * dy + dz * dz, q = sqrt(q2);
		const Four a = max(one - q2, none);
		const Four mix = a * a * a * Four(viscous * kPoly6 / kRestDensity);
		// strongest halfway from touching to out of reach
		const Four pull = max(q - Four(0.5f), none) * max(one - q, none) * Four(16.f * cohesion) / max(q, Four(kSamePlace));
		sx = sx + (Four::pick(m_vel.x.data(), at) - vx) * mix - dx * pull;
		sy = sy + (Four::pick(m_vel.y.data(), at) - vy) * mix - dy * pull;
		sz = sz + (Four::pick(m_vel.z.data(), at) - vz) * mix - dz * pull;
	}
	return glm::vec3(sx.sum(), sy.sum(), sz.sum());
}

// Balls that don't overlap, with friction from how far they slid along each
// other since the substep began.
void ParticleSolver::solveContacts(const ParticlePhysics& physics, bool last)
{
	const float touch = physics.radius * 2.f, reach = physics.radius * kDynamicReach;
	for (size_t i = 0; i < m_ids.size(); ++i) {
		const glm::vec3 pos = m_pos.at(i), moved = pos - m_prev[i];
		glm::vec3 shift(0.f);
		int count = 0;
		float fastest = m_speed[i];
		eachNeighbour(i, [&](size_t j) {
			const glm::vec3 d = pos - m_pos.at(j);
			const float dist = glm::length(d);
			if (dist >= reach) return;
			fastest = std::max(fastest, m_speed[j]);
			const glm::vec3 n = awayFrom(d, dist, m_ids[i], m_ids[j]);
			if (dist >= touch) {
				if (physics.cohesion > 0.f) {
					shift -= n * (0.5f * kDynamicCohesion * physics.cohesion * (dist - touch));
					++count;
				}
				return;
			}
			const float depth = touch - dist;
			shift += n * (0.5f * depth);
			++count;
			const glm::vec3 slid = moved - (m_pos.at(j) - m_prev[j]);
			const glm::vec3 along = slid - n * glm::dot(slid, n);
			const float len = glm::length(along);
			if (len > 1e-9f) shift -= along * (0.5f * std::min(1.f, physics.friction * depth / len));
		});
		if (last) m_fastest[i] = fastest;
		m_shift[i] = count > 0 ? shift * (kContactRelax / float(count)) : glm::vec3(0.f);
	}
}

void ParticleSolver::keepOut(glm::vec3& p, float radius, const std::vector<CollisionShape>& colliders) const
{
	for (const CollisionShape& c : colliders) {
		glm::vec3 n;
		const float d = c.distance(p, n);
		if (d < radius) p += n * (radius - d);
	}
}

void ParticleSolver::step(std::vector<Particle>& particles, const EmitterParams& params, const SolverStep& now)
{
	const ParticlePhysics& physics = params.physics;
	const bool fluid = params.simulation == ParticleSimulation::Fluid;
	const float radius = physics.radius;
	const float reach = radius * (fluid ? kFluidReach : kDynamicReach);
	const int substeps = std::clamp(physics.substeps, 1, kMaxPhysicsSubsteps);
	const int iterations = std::clamp(physics.iterations, 1, kMaxPhysicsIterations);
	const float h = kParticleStep / float(substeps);
	const float dragFactor = std::exp(-std::max(0.f, now.drag) * h);
	const float share = 1.f / float(substeps);
	const float pressure = kPressureGain * glm::length(now.gravity) * h;
	const float viscous = 1.f - std::pow(1.f - std::clamp(physics.viscosity, 0.f, 0.999f), share);
	static const std::vector<CollisionShape> none;
	const std::vector<CollisionShape>& colliders = params.collide ? now.environment.colliders : none;
	const std::vector<ForceField>& forces = now.environment.forces;

	auto removeDead = [&] { std::erase_if(particles, [](const Particle& p) { return !(p.age < p.life) || !inWorld(p.pos); }); };
	for (Particle& p : particles) p.age += kParticleStep;
	removeDead();

	for (int s = 0; s < substeps; ++s) {
		// where the speeds and forces take them
		for (Particle& p : particles) {
			glm::vec3 acc = now.gravity;
			if (now.turbulence > 0.f) acc += turbulenceField(p.pos, now.time) * now.turbulence;
			if (params.forceScale != 0.f) {
				for (const ForceField& f : forces) {
					if (f.absorbRadius > 0.f && glm::distance(p.pos, f.pos) < f.absorbRadius) {
						p.age = p.life;
						break;
					}
					acc += f.at(p.pos) * params.forceScale;
				}
			}
			p.vel = (p.vel + acc * h) * dragFactor;
			if (!inWorld(p.pos + p.vel * h)) p.age = p.life;
		}
		removeDead();
		const size_t n = particles.size();
		if (n == 0) return;
		m_free.resize(n);
		for (size_t i = 0; i < n; ++i) {
			m_free[i] = particles[i].pos + particles[i].vel * h;
			keepOut(m_free[i], radius, colliders);
		}
		sortByCell(reach);

		// One more than there are, far from all: it fills up the last four of
		// a particle's neighbours and adds nothing.
		m_pos.resize(n + 1);
		m_pos.set(n, glm::vec3(kFarOff));
		m_vel.resize(n + 1);
		m_vel.set(n, glm::vec3(0.f));
		m_speed.resize(n + 1);
		m_speed[n] = 0.f;
		m_lambda.resize(n + 1);
		m_prev.resize(n);
		m_velBefore.resize(n);
		m_shift.resize(n);
		m_fastest.resize(n);
		m_ids.resize(n);
		for (size_t i = 0; i < n; ++i) {
			const Particle& p = particles[m_order[i]];
			m_ids[i] = p.id;
			m_prev[i] = p.pos;
			m_velBefore[i] = p.vel;
			m_speed[i] = glm::length(p.vel);
			m_pos.set(i, m_free[m_order[i]]);
		}
		findPairs(reach);

		for (int k = 0; k < iterations; ++k) {
			const bool last = k + 1 == iterations;
			if (fluid) solveFluid(reach, last);
			else solveContacts(physics, last);
			for (size_t i = 0; i < n; ++i) {
				const float len = glm::length(m_shift[i]);
				const float most = radius * kMaxCorrection;
				glm::vec3 pos = m_pos.at(i) + (len > most ? m_shift[i] * (most / len) : m_shift[i]);
				keepOut(pos, radius, colliders);
				m_pos.set(i, pos);
			}
		}

		// the speed is how far each one got
		for (size_t i = 0; i < n; ++i) {
			glm::vec3 vel = (m_pos.at(i) - m_prev[i]) / h;
			const float len = glm::length(vel);
			const float most = std::max(m_fastest[i], radius * kPushSpeed) + pressure;
			if (len > most) vel *= most / len;
			m_vel.set(i, glm::mix(m_velBefore[i], vel, std::clamp(particles[m_order[i]].age / kNewborn, 0.f, 1.f)));
		}

		for (size_t i = 0; i < n; ++i) {
			const glm::vec3 own = m_vel.at(i);
			glm::vec3 pos = m_pos.at(i), vel = own;
			bool touching = false;
			if (fluid) {
				vel += blendFluid(i, reach, viscous, physics.cohesion * kFluidCohesion * h);
			} else {
				glm::vec3 bounced(0.f);
				eachNeighbour(i, [&](size_t j) {
					const glm::vec3 d = pos - m_pos.at(j);
					const float dist = glm::length(d);
					if (dist >= radius * 2.04f) return;
					touching = true;
					const glm::vec3 nrm = awayFrom(d, dist, m_ids[i], m_ids[j]);
					const float hit = -glm::dot(m_velBefore[i] - m_velBefore[j], nrm);
					if (hit < kImpactSpeed) return;
					const float lacks = physics.bounce * hit - glm::dot(own - m_vel.at(j), nrm);
					if (lacks > 0.f) bounced += nrm * (0.5f * lacks);
				});
				vel += bounced;
			}

			Particle& p = particles[m_order[i]];
			for (const CollisionShape& c : colliders) {
				glm::vec3 nrm;
				if (c.distance(pos, nrm) >= radius * 1.02f) continue;
				touching = true;
				const float hit = -glm::dot(m_velBefore[i], nrm);
				float vn = glm::dot(vel, nrm);
				const glm::vec3 vt = vel - nrm * vn;
				if (hit > kImpactSpeed) vn = std::max(vn, c.bounce * hit);
				vel = vt * std::pow(1.f - c.friction, share) + nrm * vn;
				// As for free particles: a whole loss kills on any touch.
				if (c.lifeLoss >= 1.f) p.age = p.life;
				else if (hit > kImpactSpeed) p.age += c.lifeLoss * p.life;
			}
			if (!fluid && touching && glm::length(vel) < radius * kSleepSpeed) {
				vel = glm::vec3(0.f);
				pos = m_prev[i];
			}
			p.pos = pos;
			p.vel = vel;
		}
		removeDead();
	}

	const bool spinCurve = params.spinOverLife.animated() || params.spinOverLife.constant != 1.f;
	for (Particle& p : particles) {
		const float turn = spinCurve ? params.spinOverLife.eval(std::clamp(p.age / p.life, 0.f, 1.f)) : 1.f;
		p.rotation += p.spin * turn * kParticleStep * std::min(1.f, glm::length(p.vel) / kSpinSpeed);
	}
}

} // namespace fx
