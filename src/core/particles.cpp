#include "core/particles.h"

#include "core/particle_solver.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <numeric>
#include <cmath>
#include <iterator>

namespace fx {

namespace {
	const glm::vec3 kUp(0.f, 1.f, 0.f);

	bool isOne(const FloatCurve& c) { return !c.animated() && c.constant == 1.f; }
	bool isZero(const FloatCurve& c) { return !c.animated() && c.constant == 0.f; }

	glm::vec3 point(const glm::mat4& m, const glm::vec3& p) { return glm::vec3(m * glm::vec4(p, 1.f)); }
	glm::vec3 dir(const glm::mat4& m, const glm::vec3& d) { return glm::vec3(m * glm::vec4(d, 0.f)); }

	/// The rotation that takes +Y to the unit vector d.
	glm::quat fromUp(const glm::vec3& d)
	{
		if (d.y < -0.9999f) return glm::angleAxis(glm::pi<float>(), glm::vec3(1.f, 0.f, 0.f));
		return glm::normalize(glm::quat(1.f + d.y, d.z, 0.f, -d.x));
	}
}

// ---------------------------------------------------------------------------
// forces and colliders
// ---------------------------------------------------------------------------

glm::vec3 ForceField::at(const glm::vec3& p) const
{
	glm::vec3 to = pos - p;
	// A vortex works on the distance from its axis, the others from the centre.
	if (kind == ForceKind::Vortex) to -= axis * glm::dot(to, axis);
	const float dist = glm::length(to);
	if (radius > 0.f && dist >= radius) return glm::vec3(0.f);
	float f = strength;
	switch (falloff) {
	case ForceFalloff::Constant: break;
	case ForceFalloff::Linear:
		if (radius > 0.f) f *= 1.f - dist / radius;
		break;
	case ForceFalloff::InverseSquare: f /= 1.f + dist * dist; break;
	}
	switch (kind) {
	case ForceKind::Attractor: return dist > 1e-5f ? to * (f / dist) : glm::vec3(0.f);
	case ForceKind::Repulser: return dist > 1e-5f ? to * (-f / dist) : glm::vec3(0.f);
	case ForceKind::Vortex: return dist > 1e-5f ? glm::cross(axis, to) * (-f / dist) : glm::vec3(0.f);
	case ForceKind::Wind: return axis * f;
	}
	return glm::vec3(0.f);
}

float CollisionShape::distance(const glm::vec3& p, glm::vec3& normal) const
{
	const glm::vec3 l = point(toLocal, p);
	glm::vec3 n = kUp;
	float d = 0.f;
	switch (shape) {
	case ColliderShape::Plane:
		d = l.y;
		break;
	case ColliderShape::Sphere: {
		const float len = glm::length(l);
		if (len > 1e-6f) n = l / len;
		d = len - radius;
		break;
	}
	case ColliderShape::Box: {
		const glm::vec3 q = glm::abs(l) - half;
		const glm::vec3 sign(l.x < 0.f ? -1.f : 1.f, l.y < 0.f ? -1.f : 1.f, l.z < 0.f ? -1.f : 1.f);
		const int axis = q.x > q.y ? (q.x > q.z ? 0 : 2) : (q.y > q.z ? 1 : 2);
		const glm::vec3 out = glm::max(q, glm::vec3(0.f));
		if (inside || q[axis] <= 0.f) {
			// within the box, or kept in it: the nearest wall decides
			n = glm::vec3(0.f);
			n[axis] = sign[axis];
			d = q[axis];
		} else {
			d = glm::length(out);
			n = out / d * sign;
		}
		break;
	}
	}
	if (inside) {
		d = -d;
		n = -n;
	}
	// Normals go back with the inverse transpose; the distance shrinks with it.
	const glm::vec3 nw = glm::transpose(glm::mat3(toLocal)) * n;
	const float k = glm::length(nw);
	if (k < 1e-12f) {
		normal = kUp;
		return d;
	}
	normal = nw / k;
	return d / k;
}

float CollisionShape::collide(glm::vec3& pos, glm::vec3& vel, float r, bool* touched) const
{
	glm::vec3 n;
	const float d = distance(pos, n);
	if (d >= r) return 0.f;
	if (touched) *touched = true;
	pos += n * (r - d);
	const float vn = glm::dot(vel, n);
	if (vn >= 0.f) return 0.f;
	const glm::vec3 vt = vel - n * vn;
	vel = vt * (1.f - friction) - n * (vn * bounce);
	return -vn;
}

void buildEnvironment(const Effect& effect, float effectTime, SimEnvironment& out)
{
	out.clear();
	for (const Track& t : effect.tracks) {
		if (!t.affector() || !t.enabled || !t.contains(effectTime)) continue;
		const float local = t.localTime(effectTime);
		const glm::mat4 m = t.transform.eval(local);
		if (const auto* f = t.as<ForceTrackData>()) {
			const float strength = f->strength.eval(local) * t.envelope(local);
			if (strength == 0.f && f->absorbRadius <= 0.f) continue;
			const glm::vec3 axis = dir(m, f->kind == ForceKind::Wind ? glm::vec3(1.f, 0.f, 0.f) : kUp);
			const float axisLen = glm::length(axis);
			const float scale = std::max({ glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])) });
			ForceField ff;
			ff.kind = f->kind;
			ff.falloff = f->falloff;
			ff.pos = glm::vec3(m[3]);
			ff.axis = axisLen > 1e-6f ? axis / axisLen : kUp;
			ff.strength = strength;
			ff.radius = std::max(0.f, f->radius) * scale;
			ff.absorbRadius = std::max(0.f, f->absorbRadius) * scale;
			out.forces.push_back(ff);
		} else if (const auto* c = t.as<ColliderTrackData>()) {
			if (std::abs(glm::determinant(m)) < 1e-12f) continue;	// squashed flat: nothing to hit
			CollisionShape cs;
			cs.shape = c->shape;
			cs.toLocal = glm::inverse(m);
			cs.radius = std::max(0.f, c->radius);
			cs.half = glm::max(c->size, glm::vec3(0.f)) * 0.5f;
			cs.inside = c->inside;
			cs.bounce = std::clamp(c->bounce, 0.f, 1.f);
			cs.friction = std::clamp(c->friction, 0.f, 1.f);
			cs.lifeLoss = std::clamp(c->lifeLoss, 0.f, 1.f);
			out.colliders.push_back(cs);
		}
	}
}

// ---------------------------------------------------------------------------
// emitting from a mesh
// ---------------------------------------------------------------------------

void EmitSurface::add(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c)
{
	const glm::vec3 n = glm::cross(b - a, c - a);
	const float len = glm::length(n);
	if (!(len > 1e-12f)) return;	// no area, or not a number
	triangles.push_back({ a, b - a, c - a, n / len });
	m_areas.push_back(len * 0.5f);
}

void EmitSurface::finish()
{
	double total = 0.0;
	for (float a : m_areas) total += double(a);
	cdf.resize(m_areas.size());
	double sum = 0.0;
	for (size_t i = 0; i < m_areas.size(); ++i) {
		sum += double(m_areas[i]);
		cdf[i] = float(sum / total);
	}
	if (!cdf.empty()) cdf.back() = 1.f;
	m_areas.clear();
	m_areas.shrink_to_fit();
}

void EmitSurface::sample(float pick, float u, float v, glm::vec3& pos, glm::vec3& normal) const
{
	if (triangles.empty() || cdf.size() != triangles.size()) return;
	const size_t i = std::min(size_t(std::upper_bound(cdf.begin(), cdf.end(), pick) - cdf.begin()), triangles.size() - 1);
	if (u + v > 1.f) {
		u = 1.f - u;
		v = 1.f - v;
	}
	const Triangle& t = triangles[i];
	pos = t.a + t.ab * u + t.ac * v;
	normal = t.normal;
}

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

float particleRandom(uint32_t id, uint32_t channel)
{
	uint32_t h = id * 0x9E3779B1u + channel * 0x85EBCA77u + 0x165667B1u;
	h ^= h >> 15;
	h *= 0x2C1B3C6Du;
	h ^= h >> 12;
	h *= 0x297A2D39u;
	h ^= h >> 15;
	return float(h >> 8) * (1.f / 16777216.f);
}

glm::quat meshParticleRotation(ParticleOrient orient, const glm::vec3& vel, float rotationDeg, uint32_t id,
	const glm::vec3& up)
{
	const float angle = glm::radians(rotationDeg);
	switch (orient) {
	case ParticleOrient::Camera: {
		const float y = particleRandom(id, 1) * 2.f - 1.f;
		const float a = particleRandom(id, 2) * glm::two_pi<float>();
		const float r = std::sqrt(std::max(0.f, 1.f - y * y));
		return glm::angleAxis(angle, glm::vec3(r * std::cos(a), y, r * std::sin(a)));
	}
	case ParticleOrient::Velocity: {
		const float speed = glm::length(vel);
		return fromUp(speed > 1e-5f ? vel / speed : up) * glm::angleAxis(angle, kUp);
	}
	case ParticleOrient::Horizontal:
		// Laid down as a flat sprite lies (particle.vert): the model's +X on
		// +Z, its +Y on +X and its +Z up, before the turn about the up axis.
		return fromUp(up) * glm::angleAxis(angle, kUp) * glm::quat(0.5f, -0.5f, -0.5f, -0.5f);
	case ParticleOrient::Vertical: break;
	}
	return fromUp(up) * glm::angleAxis(angle, kUp);
}

glm::vec3 turbulenceField(const glm::vec3& p, float t)
{
	// Sums of sines with rotated frequencies: cheap, smooth and repeatable.
	const glm::vec3 q = p * 1.7f;
	return {
		std::sin(q.y * 1.3f + t * 1.1f) + std::sin(q.z * 2.1f - t * 0.7f) * 0.5f,
		std::sin(q.z * 1.1f + t * 0.9f) + std::sin(q.x * 1.9f + t * 1.3f) * 0.5f,
		std::sin(q.x * 1.5f - t * 1.2f) + std::sin(q.y * 2.3f + t * 0.8f) * 0.5f,
	};
}

// ---------------------------------------------------------------------------
// the simulation
// ---------------------------------------------------------------------------

struct ParticleSystem::Now {
	float radius, coneAngle, arc;
	glm::vec3 boxSize;
	float lifeMin, lifeMax, speedMin, speedMax;
};

ParticleSystem::Solver::Solver() = default;
ParticleSystem::Solver::~Solver() = default;
ParticleSystem::Solver::Solver(const Solver&) {}

void ParticleSystem::reset(uint32_t seed, uint32_t firstId)
{
	m_stream = m_streamed ? std::make_shared<SolverStream>() : nullptr;
	m_freeSlots.clear();
	m_slots = 0;
	m_particles.clear();
	m_trails.clear();
	m_rng.reseed(seed);
	m_time = 0.f;
	m_emitCarry = 0.f;
	m_steps = 0;
	m_shift = 0.f;
	m_nextId = std::max(1u, firstId);
	m_bursts = 0;
	m_haveLastXform = false;
	m_lastXform = glm::mat4(1.f);
}

// The order of the random draws below is part of the file format: changing
// it changes what every saved effect looks like.
void ParticleSystem::emit(const EmitterParams& p, const Now& now, const glm::mat4& emitter, const glm::vec3& emitterVel,
	float frac)
{
	if (int(m_particles.size()) >= p.particleCap()) return;
	Particle pt;
	pt.id = m_nextId++;

	const float arc = glm::radians(now.arc);
	glm::vec3 pos(0.f), heading(0.f, 1.f, 0.f);
	switch (p.shape) {
	case EmitterShape::Point:
		heading = m_rng.direction();
		break;
	case EmitterShape::Sphere: {
		heading = m_rng.direction();
		const float r = p.emitFromSurface ? now.radius : now.radius * std::cbrt(m_rng.unit());
		pos = heading * r;
		break;
	}
	case EmitterShape::Cone: {
		const float a = glm::radians(now.coneAngle) * std::sqrt(m_rng.unit());
		const float phi = m_rng.range(0.f, arc);
		heading = { std::sin(a) * std::cos(phi), std::cos(a), std::sin(a) * std::sin(phi) };
		const float r = now.radius * std::sqrt(m_rng.unit());
		pos = { r * std::cos(phi), 0.f, r * std::sin(phi) };
		break;
	}
	case EmitterShape::Box:
		if (p.emitFromSurface) {
			// a face in proportion to its area, then a point on it
			const glm::vec3 s = glm::abs(now.boxSize);
			const glm::vec3 area(s.y * s.z, s.x * s.z, s.x * s.y);
			const float pick = m_rng.unit() * (area.x + area.y + area.z);
			const int axis = pick < area.x ? 0 : (pick < area.x + area.y ? 1 : 2);
			pos = glm::vec3(m_rng.range(-0.5f, 0.5f), m_rng.range(-0.5f, 0.5f), m_rng.range(-0.5f, 0.5f));
			pos[axis] = pos[axis] < 0.f ? -0.5f : 0.5f;
			pos *= now.boxSize;
		} else {
			pos = glm::vec3(m_rng.range(-0.5f, 0.5f), m_rng.range(-0.5f, 0.5f), m_rng.range(-0.5f, 0.5f)) * now.boxSize;
		}
		break;
	case EmitterShape::Ring: {
		const float phi = m_rng.range(0.f, arc);
		const glm::vec3 radial(std::cos(phi), 0.f, std::sin(phi));
		pos = radial * now.radius;
		// outwards, tilted up by the cone angle
		const float up = glm::radians(now.coneAngle);
		heading = glm::normalize(radial * std::cos(up) + glm::vec3(0.f, std::sin(up), 0.f));
		break;
	}
	case EmitterShape::Hemisphere: {
		const float y = m_rng.unit();
		const float phi = m_rng.range(0.f, arc);
		const float flat = std::sqrt(std::max(0.f, 1.f - y * y));
		heading = { flat * std::cos(phi), y, flat * std::sin(phi) };
		const float r = p.emitFromSurface ? now.radius : now.radius * std::cbrt(m_rng.unit());
		pos = heading * r;
		break;
	}
	case EmitterShape::Line:
		pos = { m_rng.range(-0.5f, 0.5f) * p.length, 0.f, 0.f };
		break;
	case EmitterShape::Torus: {
		const float phi = m_rng.range(0.f, arc);
		const float theta = m_rng.range(0.f, glm::two_pi<float>());
		const float r = p.emitFromSurface ? p.tubeRadius : p.tubeRadius * std::sqrt(m_rng.unit());
		const glm::vec3 radial(std::cos(phi), 0.f, std::sin(phi));
		heading = radial * std::cos(theta) + glm::vec3(0.f, std::sin(theta), 0.f);
		pos = radial * now.radius + heading * r;
		break;
	}
	case EmitterShape::Mesh:
		if (m_surface && !m_surface->empty()) {
			const float pick = m_rng.unit(), u = m_rng.unit(), v = m_rng.unit();
			m_surface->sample(pick, u, v, pos, heading);
		} else {
			heading = m_rng.direction();
		}
		break;
	}

	switch (p.direction) {
	case EmitDirection::Shape: break;
	case EmitDirection::Outward:
	case EmitDirection::Inward: {
		const float len = glm::length(pos);
		if (len > 1e-6f) heading = pos / len;
		if (p.direction == EmitDirection::Inward) heading = -heading;
		break;
	}
	case EmitDirection::Up: heading = kUp; break;
	case EmitDirection::Random: heading = m_rng.direction(); break;
	}

	const float speed = m_rng.range(now.speedMin, now.speedMax);
	pt.life = std::max(0.01f, m_rng.range(now.lifeMin, now.lifeMax));
	pt.sizeScale = 1.f + m_rng.range(-p.sizeRandom, p.sizeRandom);
	pt.rotation = m_rng.range(p.rotationMin, p.rotationMax);
	pt.spin = m_rng.range(p.spinMin, p.spinMax);

	glm::vec3 vel = heading * speed;
	if (p.inEffectSpace()) {
		// where the emitter was frac of a step ago: an even trail, not clumps
		pos = point(emitter, pos) - emitterVel * (frac * kParticleStep);
		vel = dir(emitter, vel) + emitterVel * p.inheritVelocity;
	}
	pt.pos = pos;
	pt.vel = vel;
	// Spread particles emitted within one step over that step.
	pt.age = frac * kParticleStep;
	pt.pos += pt.vel * pt.age;
	if (m_stream && p.solved()) {
		if (m_freeSlots.empty()) {
			pt.slot = m_slots++;
		} else {
			pt.slot = m_freeSlots.back();
			m_freeSlots.pop_back();
		}
		m_stream->steps.back().spawns.push_back(pt);
	}
	m_particles.push_back(pt);
}

void ParticleSystem::step(const EmitterParams& p, const glm::mat4& emitter, const SimEnvironment* env, float emission)
{
	emission = std::clamp(emission, 0.f, 1.f);	// scales the rate; bursts fire whole, once a lap
	const float dt = kParticleStep;
	const float t0 = float(m_steps) * dt - m_shift;
	const float t1 = t0 + dt;
	if (!m_haveLastXform) {
		m_lastXform = emitter;
		m_haveLastXform = true;
	}
	const glm::vec3 emitterVel = (glm::vec3(emitter[3]) - glm::vec3(m_lastXform[3])) / dt;

	const glm::vec3 gravity = p.gravity.eval(t1);
	const float turbulence = p.turbulence.eval(t1);
	const float dragFactor = std::exp(-std::max(0.f, p.drag.eval(t1)) * dt);
	const bool speedCurve = !isOne(p.speedOverLife), spinCurve = !isOne(p.spinOverLife);
	const bool forces = env && !env->forces.empty() && p.forceScale != 0.f;
	const bool colliders = env && !env->colliders.empty() && p.collide;
	// Forces and colliders live in effect space; emitter-space particles
	// visit it for them.
	const bool convert = !p.worldSpace && (forces || colliders);
	const glm::mat4 toEmitter = convert ? glm::inverse(emitter) : glm::mat4(1.f);
	const float radius = std::max(0.f, p.collisionRadius);

	if (p.solved()) {
		SolverStep now;
		now.time = t1;
		now.gravity = gravity;
		now.turbulence = turbulence;
		now.drag = p.drag.eval(t1);
		if (env) now.environment = *env;
		if (m_stream) {
			// What a collider or an attractor kills keeps its slot until its
			// lifetime is up: only the one solving knows about it.
			std::erase_if(m_particles, [&](Particle& pt) {
				pt.age += dt;
				if (pt.age < pt.life) return false;
				m_freeSlots.push_back(pt.slot);
				return true;
			});
			m_stream->steps.push_back(std::move(now));
		} else {
			if (!m_solver.made) m_solver.made = std::make_unique<ParticleSolver>();
			m_solver.made->step(m_particles, p, now);
		}
	}

	// Age and move the living particles.
	size_t alive = p.solved() ? m_particles.size() : 0;
	for (size_t i = alive; i < m_particles.size(); ++i) {
		Particle pt = m_particles[i];
		pt.age += dt;
		if (pt.age >= pt.life) continue;
		glm::vec3 acc = gravity;
		if (turbulence > 0.f)
			acc += turbulenceField(pt.pos, t1) * turbulence;
		if (forces) {
			const glm::vec3 at = convert ? point(emitter, pt.pos) : pt.pos;
			glm::vec3 push(0.f);
			bool absorbed = false;
			for (const ForceField& f : env->forces) {
				if (f.absorbRadius > 0.f && glm::distance(at, f.pos) < f.absorbRadius) {
					absorbed = true;
					break;
				}
				push += f.at(at);
			}
			if (absorbed) continue;
			acc += (convert ? dir(toEmitter, push) : push) * p.forceScale;
		}
		pt.vel = (pt.vel + acc * dt) * dragFactor;
		const float age = speedCurve || spinCurve ? std::clamp(pt.age / pt.life, 0.f, 1.f) : 0.f;
		if (speedCurve) pt.pos += pt.vel * (p.speedOverLife.eval(age) * dt);
		else pt.pos += pt.vel * dt;
		if (spinCurve) pt.rotation += pt.spin * (p.spinOverLife.eval(age) * dt);
		else pt.rotation += pt.spin * dt;
		if (colliders) {
			glm::vec3 pos = convert ? point(emitter, pt.pos) : pt.pos;
			glm::vec3 vel = convert ? dir(emitter, pt.vel) : pt.vel;
			const glm::vec3 pos0 = pos, vel0 = vel;
			for (const CollisionShape& c : env->colliders) {
				bool touched = false;
				const float impact = c.collide(pos, vel, radius, &touched);
				// A full life loss kills on any touch, however slow; a partial
				// one only on a real hit, so particles can rest on a floor.
				if (touched && c.lifeLoss >= 1.f) pt.age = pt.life;
				else if (impact > kImpactSpeed && c.lifeLoss > 0.f) pt.age += c.lifeLoss * pt.life;
			}
			if (pos != pos0 || vel != vel0) {
				pt.pos = convert ? point(toEmitter, pos) : pos;
				pt.vel = convert ? dir(toEmitter, vel) : vel;
			}
			if (pt.age >= pt.life) continue;
		}
		m_particles[alive++] = pt;
	}
	m_particles.resize(alive);

	Now now;
	now.radius = p.radius.eval(t1);
	now.coneAngle = p.coneAngle.eval(t1);
	now.arc = std::clamp(p.arc.eval(t1), 0.f, 360.f);
	now.boxSize = p.boxSize.eval(t1);
	now.lifeMin = p.lifeMin.eval(t1);
	now.lifeMax = p.lifeMax.eval(t1);
	now.speedMin = p.speedMin.eval(t1);
	now.speedMax = p.speedMax.eval(t1);

	// Emit: the bursts, then the rate.
	if (p.burstCount > 0) {
		// Repeats come no faster than once a step.
		const float interval = p.burstInterval > 0.f ? std::max(p.burstInterval, dt) : 0.f;
		const bool due = m_bursts == 0 ? p.burstTime < t1 + 1e-6f
			: (interval > 0.f && p.burstTime + interval * float(m_bursts) < t1 + 1e-6f);
		// A burst that finds the emitter full waits for room rather than
		// being lost.
		const int room = std::max(0, p.particleCap() - int(m_particles.size()));
		if (due && room > 0) {
			for (int i = 0, n = std::min(p.burstCount, room); i < n; ++i)
				emit(p, now, emitter, emitterVel, m_rng.unit());
			++m_bursts;
		}
	}
	const float rate = std::max(0.f, p.rate.eval(t1) * p.rateScale.eval(t1)) * emission;
	m_emitCarry += rate * dt;
	// Cap the carry at the free room so a huge rate can't overflow the count.
	const float room = float(std::max(0, p.particleCap() - int(m_particles.size())));
	if (!(m_emitCarry <= room)) m_emitCarry = room;
	const int count = int(m_emitCarry);
	m_emitCarry -= float(count);
	for (int i = 0; i < count; ++i)
		emit(p, now, emitter, emitterVel, (float(i) + 0.5f) / float(count));
	if (m_stream && p.solved()) m_stream->steps.back().slots = m_slots;

	m_lastXform = emitter;
	++m_steps;
	m_time = float(m_steps) * dt - m_shift;
	if (m_trail > 0.f && !p.solved()) recordTrails(p, emitter);
}

void ParticleSystem::recordTrails(const EmitterParams& p, const glm::mat4& emitter)
{
	const int64_t now = int64_t(m_steps);
	const int64_t length = std::max<int64_t>(1, int64_t(std::ceil(m_trail / kParticleStep)));
	// About 24 points a trail, on the same steps for all of them so that a
	// point stays where it is until the trail's end has passed it.
	const int64_t every = std::max<int64_t>(1, (length + 23) / 24);
	auto byId = [](const ParticleTrail& a, uint32_t id) { return a.id < id; };
	const size_t known = m_trails.size();
	for (const Particle& pt : m_particles) {
		const auto end = m_trails.begin() + std::ptrdiff_t(known);
		auto it = std::lower_bound(m_trails.begin(), end, pt.id, byId);
		ParticleTrail* trail = it != end && it->id == pt.id ? &*it : nullptr;
		if (!trail) {
			if (m_trails.size() >= kMaxTrails || pt.age > kParticleStep) continue;
			trail = &m_trails.emplace_back();
			trail->id = pt.id;
		} else if (trail->headStep % every == 0 || trail->points.empty()) {
			trail->points.emplace_back(trail->headStep, trail->head);
		}
		trail->age = std::clamp(pt.age / pt.life, 0.f, 1.f);
		trail->sizeScale = pt.sizeScale;
		trail->head = p.inEffectSpace() ? pt.pos : point(emitter, pt.pos);
		trail->headStep = now;
	}
	std::sort(m_trails.begin() + std::ptrdiff_t(known), m_trails.end(),
		[](const ParticleTrail& a, const ParticleTrail& b) { return a.id < b.id; });
	std::inplace_merge(m_trails.begin(), m_trails.begin() + std::ptrdiff_t(known), m_trails.end(),
		[](const ParticleTrail& a, const ParticleTrail& b) { return a.id < b.id; });
	std::erase_if(m_trails, [&](ParticleTrail& trail) {
		if (trail.headStep < now) trail.age = 1.f;	// it died
		// one point past the end stays, for the end to lie between
		size_t gone = 0;
		while (gone + 1 < trail.points.size() && now - trail.points[gone + 1].first >= length) ++gone;
		trail.points.erase(trail.points.begin(), trail.points.begin() + std::ptrdiff_t(gone));
		return now - trail.headStep >= length;
	});
}

void ParticleSystem::absorb(ParticleSystem& other, int maxParticles)
{
	// the two count their steps apart
	const int64_t later = int64_t(m_steps) - int64_t(other.m_steps);
	for (ParticleTrail& trail : other.m_trails) {
		trail.headStep += later;
		for (auto& [step, pos] : trail.points) step += later;
	}
	const auto middle = std::ptrdiff_t(m_trails.size());
	m_trails.insert(m_trails.end(), std::make_move_iterator(other.m_trails.begin()), std::make_move_iterator(other.m_trails.end()));
	other.m_trails.clear();
	std::inplace_merge(m_trails.begin(), m_trails.begin() + middle, m_trails.end(),
		[](const ParticleTrail& a, const ParticleTrail& b) { return a.id < b.id; });
	m_particles.insert(m_particles.end(), other.m_particles.begin(), other.m_particles.end());
	m_nextId = std::max(m_nextId, other.m_nextId);
	other.m_particles.clear();
	const size_t cap = size_t(std::max(0, maxParticles));
	if (m_particles.size() <= cap) return;
	// Over the cap: drop the ones closest to dying, keeping the rest in order.
	std::vector<uint32_t> byLeft(m_particles.size());
	std::iota(byLeft.begin(), byLeft.end(), 0u);
	auto left = [&](uint32_t i) { return m_particles[i].life - m_particles[i].age; };
	std::nth_element(byLeft.begin(), byLeft.begin() + std::ptrdiff_t(cap), byLeft.end(),
		[&](uint32_t a, uint32_t b) { return left(a) > left(b) || (left(a) == left(b) && a < b); });
	std::vector<char> keep(m_particles.size(), 0);
	for (size_t k = 0; k < cap; ++k) keep[byLeft[k]] = 1;
	size_t w = 0;
	for (size_t i = 0; i < m_particles.size(); ++i)
		if (keep[i]) m_particles[w++] = m_particles[i];
	m_particles.resize(w);
}

void ParticleSystem::jumpTo(const EmitterParams& p, float trackTime, bool keepMotion, float burstsFrom)
{
	m_shift += m_time - trackTime;
	m_time = trackTime;
	if (!keepMotion) m_haveLastXform = false;	// no emitter velocity across the jump
	if (p.burstCount > 0) {
		const float interval = p.burstInterval > 0.f ? std::max(p.burstInterval, kParticleStep) : 0.f;
		const float last = std::min(trackTime, burstsFrom) - 1e-6f;	// a burst at exactly trackTime fires on the next step
		int fired = 0;
		if (p.burstTime < last)
			fired = interval > 0.f ? int(std::floor((last - p.burstTime) / interval)) + 1 : 1;
		m_bursts = fired;
	}
}

void ParticleSystem::visuals(const EmitterParams& p, const glm::mat4& toEffect, std::vector<ParticleVisual>& out) const
{
	const int tiles = std::clamp(p.tilesX, 1, 64) * std::clamp(p.tilesY, 1, 64);
	if (m_stream && p.solved()) return;	// whoever solves them draws them
	const bool speedCurve = !p.solved() && !isOne(p.speedOverLife), erode = !isZero(p.erosionOverLife);
	out.reserve(out.size() + m_particles.size());
	for (const Particle& pt : m_particles) {
		const float a = std::clamp(pt.age / pt.life, 0.f, 1.f);
		ParticleVisual v;
		v.id = pt.id;
		v.size = std::max(0.f, p.sizeOverLife.eval(a) * pt.sizeScale);
		v.color = p.colorOverLife.eval(a);
		v.rotation = pt.rotation;
		if (erode) v.erosion = std::clamp(p.erosionOverLife.eval(a), 0.f, 1.f);
		if (tiles > 1) {
			int frame = 0;
			switch (p.flipMode) {
			case FlipbookMode::OverLife: frame = int(a * float(tiles)); break;
			case FlipbookMode::Random: frame = int(particleRandom(pt.id, 3) * float(tiles)); break;
			case FlipbookMode::Loop: frame = int(std::fmod(std::max(0.f, pt.age * p.flipFps), float(tiles))); break;
			}
			v.frame = float(std::clamp(frame, 0, tiles - 1));
		}
		const glm::vec3 vel = speedCurve ? pt.vel * p.speedOverLife.eval(a) : pt.vel;
		if (p.inEffectSpace()) {
			v.pos = pt.pos;
			v.vel = vel;
		} else {
			v.pos = point(toEffect, pt.pos);
			v.vel = dir(toEffect, vel);
		}
		out.push_back(v);
	}
}

} // namespace fx
