#include "core/particles.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace fx {

void ParticleSystem::reset(uint32_t seed)
{
	m_particles.clear();
	m_rng.reseed(seed);
	m_time = 0.f;
	m_emitCarry = 0.f;
	m_steps = 0;
	m_nextId = 1;
	m_burstDone = false;
	m_haveLastXform = false;
	m_lastXform = glm::mat4(1.f);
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

void ParticleSystem::emit(const EmitterParams& p, const glm::mat4& emitter, const glm::vec3& emitterVel, float frac)
{
	if (int(m_particles.size()) >= p.maxParticles) return;
	Particle pt;
	pt.id = m_nextId++;

	glm::vec3 pos(0.f), dir(0.f, 1.f, 0.f);
	switch (p.shape) {
	case EmitterShape::Point:
		dir = m_rng.direction();
		break;
	case EmitterShape::Sphere: {
		dir = m_rng.direction();
		const float r = p.emitFromSurface ? p.radius : p.radius * std::cbrt(m_rng.unit());
		pos = dir * r;
		break;
	}
	case EmitterShape::Cone: {
		const float a = glm::radians(p.coneAngle) * std::sqrt(m_rng.unit());
		const float phi = m_rng.range(0.f, glm::two_pi<float>());
		dir = { std::sin(a) * std::cos(phi), std::cos(a), std::sin(a) * std::sin(phi) };
		const float r = p.radius * std::sqrt(m_rng.unit());
		pos = { r * std::cos(phi), 0.f, r * std::sin(phi) };
		break;
	}
	case EmitterShape::Box:
		pos = glm::vec3(m_rng.range(-0.5f, 0.5f), m_rng.range(-0.5f, 0.5f), m_rng.range(-0.5f, 0.5f)) * p.boxSize;
		dir = glm::vec3(0.f, 1.f, 0.f);
		break;
	case EmitterShape::Ring: {
		const float phi = m_rng.range(0.f, glm::two_pi<float>());
		const glm::vec3 radial(std::cos(phi), 0.f, std::sin(phi));
		pos = radial * p.radius;
		// outwards, tilted up by the cone angle
		const float up = glm::radians(p.coneAngle);
		dir = glm::normalize(radial * std::cos(up) + glm::vec3(0.f, std::sin(up), 0.f));
		break;
	}
	}

	const float speed = m_rng.range(p.speedMin, p.speedMax);
	pt.life = std::max(0.01f, m_rng.range(p.lifeMin, p.lifeMax));
	pt.sizeScale = 1.f + m_rng.range(-p.sizeRandom, p.sizeRandom);
	pt.rotation = m_rng.range(0.f, 360.f);
	pt.spin = m_rng.range(p.spinMin, p.spinMax);

	glm::vec3 vel = dir * speed;
	if (p.worldSpace) {
		pos = glm::vec3(emitter * glm::vec4(pos, 1.f));
		vel = glm::vec3(emitter * glm::vec4(vel, 0.f)) + emitterVel * p.inheritVelocity;
	}
	pt.pos = pos;
	pt.vel = vel;
	// Spread particles emitted within one step over that step.
	pt.age = frac * kParticleStep;
	pt.pos += pt.vel * pt.age;
	m_particles.push_back(pt);
}

void ParticleSystem::step(const EmitterParams& p, const glm::mat4& emitter)
{
	const float dt = kParticleStep;
	const float t0 = float(m_steps) * dt;
	const float t1 = t0 + dt;
	if (!m_haveLastXform) {
		m_lastXform = emitter;
		m_haveLastXform = true;
	}
	const glm::vec3 emitterVel = (glm::vec3(emitter[3]) - glm::vec3(m_lastXform[3])) / dt;

	// Age and move the living particles.
	const float dragFactor = std::exp(-p.drag * dt);
	size_t alive = 0;
	for (size_t i = 0; i < m_particles.size(); ++i) {
		Particle pt = m_particles[i];
		pt.age += dt;
		if (pt.age >= pt.life) continue;
		glm::vec3 acc = p.gravity;
		if (p.turbulence > 0.f)
			acc += turbulenceField(pt.pos, t1) * p.turbulence;
		pt.vel = (pt.vel + acc * dt) * dragFactor;
		pt.pos += pt.vel * dt;
		pt.rotation += pt.spin * dt;
		m_particles[alive++] = pt;
	}
	m_particles.resize(alive);

	// Emit: the burst once, then the rate.
	if (!m_burstDone && p.burstCount > 0 && p.burstTime < t1 + 1e-6f) {
		const int room = std::max(0, p.maxParticles - int(m_particles.size()));
		for (int i = 0, n = std::min(p.burstCount, room); i < n; ++i)
			emit(p, emitter, emitterVel, m_rng.unit());
		m_burstDone = true;
	}
	const float rate = std::max(0.f, p.rate * p.rateScale.eval(t1));
	m_emitCarry += rate * dt;
	// Cap the carry at the free room so a huge rate can't overflow the count.
	const float room = float(std::max(0, p.maxParticles - int(m_particles.size())));
	if (!(m_emitCarry <= room)) m_emitCarry = room;
	const int count = int(m_emitCarry);
	m_emitCarry -= float(count);
	for (int i = 0; i < count; ++i)
		emit(p, emitter, emitterVel, (float(i) + 0.5f) / float(count));

	m_lastXform = emitter;
	++m_steps;
	m_time = float(m_steps) * dt;
}

void ParticleSystem::visuals(const EmitterParams& p, const glm::mat4& toEffect, std::vector<ParticleVisual>& out) const
{
	out.reserve(out.size() + m_particles.size());
	for (const Particle& pt : m_particles) {
		const float a = std::clamp(pt.age / pt.life, 0.f, 1.f);
		ParticleVisual v;
		v.id = pt.id;
		v.size = std::max(0.f, p.sizeOverLife.eval(a) * pt.sizeScale);
		v.color = p.colorOverLife.eval(a);
		v.rotation = pt.rotation;
		if (p.worldSpace) {
			v.pos = pt.pos;
			v.vel = pt.vel;
		} else {
			v.pos = glm::vec3(toEffect * glm::vec4(pt.pos, 1.f));
			v.vel = glm::vec3(toEffect * glm::vec4(pt.vel, 0.f));
		}
		out.push_back(v);
	}
}

} // namespace fx
