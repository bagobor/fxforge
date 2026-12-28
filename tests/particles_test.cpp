#include <doctest/doctest.h>

#include <limits>

#include "core/assets.h"
#include "core/bake.h"
#include "core/particles.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <vector>

using namespace fx;

namespace {
	EmitterParams emitter()
	{
		EmitterParams p;
		p.rate.constant = 120.f;
		p.burstCount = 25;
		p.turbulence.constant = 1.f;
		p.seed = 42;
		p.sizeOverLife.keys = { { 0.f, 0.1f }, { 1.f, 0.f } };
		return p;
	}
	TransformCurves moving()
	{
		TransformCurves t;
		t.position.keys = { { 0.f, glm::vec3(0.f) }, { 2.f, glm::vec3(2.f, 1.f, 0.f) } };
		return t;
	}
}

TEST_CASE("the simulation does not depend on how time is reached")
{
	const EmitterParams p = emitter();
	const TransformCurves xf = moving();
	auto at = [&](float t) { return xf.eval(t); };

	ParticleSystem a, b;
	a.reset(p.seed);
	b.reset(p.seed);
	a.simulateTo(p, 1.f, at);
	for (float t = 0.f; t < 1.f; t += 0.0137f) b.simulateTo(p, t, at);
	b.simulateTo(p, 1.f, at);
	REQUIRE(a.particles().size() == b.particles().size());
	CHECK(a.particles().size() > 25);
	for (size_t i = 0; i < a.particles().size(); ++i) {
		CHECK(a.particles()[i].id == b.particles()[i].id);
		CHECK(a.particles()[i].pos == b.particles()[i].pos);
	}

	// Going back restarts from zero and gives the same state again.
	const auto snapshot = a.particles();
	a.simulateTo(p, 0.2f, at);
	a.simulateTo(p, 1.f, at);
	REQUIRE(a.particles().size() == snapshot.size());
	CHECK(a.particles().back().pos == snapshot.back().pos);
}

TEST_CASE("bursts and the particle cap")
{
	EmitterParams p;
	p.rate.constant = 0.f;
	p.burstCount = 50;
	p.burstTime = 0.5f;
	p.lifeMin.constant = p.lifeMax.constant = 10.f;
	ParticleSystem s;
	s.reset(1);
	auto still = [](float) { return glm::mat4(1.f); };
	s.simulateTo(p, 0.49f, still);
	CHECK(s.particles().empty());
	s.simulateTo(p, 0.6f, still);
	CHECK(s.particles().size() == 50);
	s.simulateTo(p, 2.f, still);
	CHECK(s.particles().size() == 50);	// once only

	p.maxParticles = 10;
	s.reset(1);
	s.simulateTo(p, 1.f, still);
	CHECK(s.particles().size() == 10);
}

TEST_CASE("a bake matches the dynamic simulation at its frames")
{
	const EmitterParams p = emitter();
	const TransformCurves xf = moving();
	const BakeCache cache = BakeCache::bake(p, xf, 1.f, 30.f);
	CHECK(cache.frameCount() == 31);
	CHECK(cache.duration() == doctest::Approx(1.f));

	ParticleSystem s;
	s.reset(p.seed);
	s.simulateTo(p, 0.5f, [&](float t) { return xf.eval(t); });
	std::vector<ParticleVisual> dyn, baked;
	s.visuals(p, xf.eval(0.5f), dyn);
	cache.sample(0.5f, false, baked);
	REQUIRE(dyn.size() == baked.size());
	std::sort(dyn.begin(), dyn.end(), [](auto& a, auto& b) { return a.id < b.id; });
	for (size_t i = 0; i < dyn.size(); ++i) {
		CHECK(dyn[i].id == baked[i].id);
		CHECK(glm::distance(dyn[i].pos, baked[i].pos) < 1e-5f);
	}

	// Between frames: interpolated, no particle lost or doubled.
	baked.clear();
	cache.sample(0.51f, false, baked);
	for (size_t i = 1; i < baked.size(); ++i) CHECK(baked[i - 1].id < baked[i].id);

	// Save and load.
	const std::string path = (std::filesystem::temp_directory_path() / "fxforge_test.fxbake").string();
	std::string error;
	REQUIRE(cache.save(path, error));
	BakeCache loaded;
	REQUIRE(loaded.load(path, error));
	CHECK(loaded.frameCount() == cache.frameCount());
	CHECK(loaded.particleCount() == cache.particleCount());
	CHECK(loaded.frame(10).front().pos == cache.frame(10).front().pos);
	std::remove(path.c_str());
	CHECK_FALSE(loaded.load(path, error));
}

TEST_CASE("huge burst counts and rates stop at the particle cap")
{
	EmitterParams p;
	p.burstCount = std::numeric_limits<int>::max();
	p.rate.constant = std::numeric_limits<float>::max();
	p.maxParticles = 100;
	p.lifeMin.constant = p.lifeMax.constant = 10.f;
	ParticleSystem s;
	s.reset(1);
	auto still = [](float) { return glm::mat4(1.f); };
	s.simulateTo(p, 1.f, still);
	CHECK(s.particles().size() == 100);
}

namespace {
	const auto still = [](float) { return glm::mat4(1.f); };

	/// One burst of particles that stay where they were emitted.
	EmitterParams burstOf(EmitterShape shape, int count = 300)
	{
		EmitterParams p;
		p.shape = shape;
		p.rate.constant = 0.f;
		p.burstCount = count;
		p.speedMin.constant = p.speedMax.constant = 0.f;
		p.gravity.constant = glm::vec3(0.f);
		p.drag.constant = 0.f;
		p.lifeMin.constant = p.lifeMax.constant = 100.f;
		return p;
	}
	std::vector<Particle> emitted(const EmitterParams& p, float time = kParticleStep)
	{
		ParticleSystem s;
		s.reset(p.seed);
		s.simulateTo(p, time, still);
		return s.particles();
	}
	Track forceTrack(ForceKind kind, float strength)
	{
		Track t;
		t.end = 100.f;
		ForceTrackData f;
		f.kind = kind;
		f.strength.constant = strength;
		f.radius = 0.f;
		f.falloff = ForceFalloff::Constant;
		t.data = f;
		return t;
	}
	Track colliderTrack(ColliderShape shape)
	{
		Track t;
		t.end = 100.f;
		ColliderTrackData c;
		c.shape = shape;
		t.data = c;
		return t;
	}
	/// Runs an emitter with an effect's force and collider tracks.
	ParticleSystem simulated(const EmitterParams& p, const Effect& e, float time, const glm::mat4& emitter = glm::mat4(1.f))
	{
		ParticleSystem s;
		s.reset(p.seed);
		SimEnvironment env;
		s.simulateTo(p, time, [&](float) { return emitter; }, [&](float t) {
			buildEnvironment(e, t, env);
			return static_cast<const SimEnvironment*>(&env);
		});
		return s;
	}
}

TEST_CASE("each emitter shape puts particles on its own shape")
{
	EmitterParams ring = burstOf(EmitterShape::Ring);
	ring.radius.constant = 2.f;
	ring.arc.constant = 90.f;
	REQUIRE(emitted(ring).size() == 300);
	for (const Particle& pt : emitted(ring)) {
		CHECK(glm::length(glm::vec2(pt.pos.x, pt.pos.z)) == doctest::Approx(2.f));
		CHECK(pt.pos.y == doctest::Approx(0.f));
		// a quarter of the circle only
		CHECK(pt.pos.x >= -1e-4f);
		CHECK(pt.pos.z >= -1e-4f);
	}

	EmitterParams dome = burstOf(EmitterShape::Hemisphere);
	dome.radius.constant = 1.5f;
	dome.emitFromSurface = true;
	for (const Particle& pt : emitted(dome)) {
		CHECK(glm::length(pt.pos) == doctest::Approx(1.5f));
		CHECK(pt.pos.y >= 0.f);
	}
	dome.emitFromSurface = false;
	float nearest = 10.f;
	for (const Particle& pt : emitted(dome)) {
		CHECK(glm::length(pt.pos) <= 1.5f + 1e-4f);
		nearest = std::min(nearest, glm::length(pt.pos));
	}
	CHECK(nearest < 1.f);	// the volume, not only the shell

	EmitterParams line = burstOf(EmitterShape::Line);
	line.length = 4.f;
	float left = 0.f, right = 0.f;
	for (const Particle& pt : emitted(line)) {
		CHECK(std::abs(pt.pos.x) <= 2.f);
		CHECK(pt.pos.y == 0.f);
		CHECK(pt.pos.z == 0.f);
		left = std::min(left, pt.pos.x);
		right = std::max(right, pt.pos.x);
	}
	CHECK(left < -1.5f);
	CHECK(right > 1.5f);

	EmitterParams torus = burstOf(EmitterShape::Torus);
	torus.radius.constant = 2.f;
	torus.tubeRadius = 0.25f;
	for (const Particle& pt : emitted(torus)) {
		const float fromCircle = glm::length(glm::vec2(glm::length(glm::vec2(pt.pos.x, pt.pos.z)) - 2.f, pt.pos.y));
		CHECK(fromCircle <= 0.25f + 1e-4f);
	}

	EmitterParams box = burstOf(EmitterShape::Box);
	box.boxSize.constant = glm::vec3(2.f, 4.f, 6.f);
	box.emitFromSurface = true;
	for (const Particle& pt : emitted(box)) {
		const glm::vec3 q = glm::abs(pt.pos) - glm::vec3(1.f, 2.f, 3.f);
		CHECK(std::max({ q.x, q.y, q.z }) == doctest::Approx(0.f));	// on a face
	}
}

TEST_CASE("the emit direction replaces the shape's own heading")
{
	EmitterParams p = burstOf(EmitterShape::Sphere, 100);
	p.radius.constant = 1.f;
	p.emitFromSurface = true;
	p.speedMin.constant = p.speedMax.constant = 2.f;

	p.direction = EmitDirection::Up;
	for (const Particle& pt : emitted(p)) CHECK(glm::distance(pt.vel, glm::vec3(0.f, 2.f, 0.f)) < 1e-4f);
	p.direction = EmitDirection::Outward;
	for (const Particle& pt : emitted(p)) CHECK(glm::dot(pt.vel, glm::normalize(pt.pos)) == doctest::Approx(2.f));
	p.direction = EmitDirection::Inward;
	for (const Particle& pt : emitted(p)) CHECK(glm::dot(pt.vel, glm::normalize(pt.pos)) == doctest::Approx(-2.f));

	// A box has no heading of its own: straight up unless told otherwise.
	EmitterParams box = burstOf(EmitterShape::Box, 100);
	box.speedMin.constant = box.speedMax.constant = 1.f;
	for (const Particle& pt : emitted(box)) CHECK(pt.vel.y == doctest::Approx(1.f));
	box.direction = EmitDirection::Random;
	float down = 0.f;
	for (const Particle& pt : emitted(box)) {
		CHECK(glm::length(pt.vel) == doctest::Approx(1.f));
		down = std::min(down, pt.vel.y);
	}
	CHECK(down < -0.5f);
}

TEST_CASE("emitter curves run over the track's time")
{
	// A ring that grows from 1 to 3 over two seconds and emits only in the
	// second one.
	EmitterParams p = burstOf(EmitterShape::Ring, 0);
	p.radius.keys = { { 0.f, 1.f }, { 2.f, 3.f } };
	p.rate.keys = { { 0.f, 0.f, Interp::Step }, { 1.f, 60.f } };
	CHECK(emitted(p, 0.99f).empty());
	const std::vector<Particle> all = emitted(p, 2.f);
	REQUIRE(all.size() == doctest::Approx(60).epsilon(0.05));
	auto ringRadius = [](const Particle& pt) { return glm::length(glm::vec2(pt.pos.x, pt.pos.z)); };
	CHECK(ringRadius(all.front()) == doctest::Approx(2.f).epsilon(0.02));
	CHECK(ringRadius(all.back()) == doctest::Approx(3.f).epsilon(0.02));

	// The rate scale multiplies the rate.
	p.rateScale.constant = 0.5f;
	CHECK(emitted(p, 2.f).size() == doctest::Approx(30).epsilon(0.1));
}

TEST_CASE("bursts repeat at their interval")
{
	EmitterParams p = burstOf(EmitterShape::Point, 10);
	p.burstTime = 0.25f;
	p.burstInterval = 0.5f;
	CHECK(emitted(p, 0.2f).empty());
	CHECK(emitted(p, 0.3f).size() == 10);
	CHECK(emitted(p, 0.7f).size() == 10);
	CHECK(emitted(p, 0.8f).size() == 20);
	CHECK(emitted(p, 1.3f).size() == 30);
}

TEST_CASE("force fields: direction, reach and falloff")
{
	ForceField f;
	f.kind = ForceKind::Attractor;
	f.pos = glm::vec3(0.f, 1.f, 0.f);
	f.strength = 4.f;
	f.radius = 2.f;
	f.falloff = ForceFalloff::Constant;
	CHECK(glm::distance(f.at(glm::vec3(1.f, 1.f, 0.f)), glm::vec3(-4.f, 0.f, 0.f)) < 1e-5f);
	CHECK(f.at(glm::vec3(3.f, 1.f, 0.f)) == glm::vec3(0.f));	// out of reach
	CHECK(f.at(f.pos) == glm::vec3(0.f));
	f.falloff = ForceFalloff::Linear;
	CHECK(f.at(glm::vec3(1.f, 1.f, 0.f)).x == doctest::Approx(-2.f));
	f.falloff = ForceFalloff::InverseSquare;
	CHECK(f.at(glm::vec3(1.f, 1.f, 0.f)).x == doctest::Approx(-2.f));
	f.radius = 0.f;	// everywhere
	CHECK(f.at(glm::vec3(3.f, 1.f, 0.f)).x == doctest::Approx(-0.4f));

	f.kind = ForceKind::Repulser;
	f.falloff = ForceFalloff::Constant;
	CHECK(glm::distance(f.at(glm::vec3(0.f, 3.f, 0.f)), glm::vec3(0.f, 4.f, 0.f)) < 1e-5f);

	f.kind = ForceKind::Wind;
	f.axis = glm::vec3(0.f, 0.f, 1.f);
	CHECK(f.at(glm::vec3(5.f)) == glm::vec3(0.f, 0.f, 4.f));

	// A vortex pushes around its axis: across both the axis and the way out,
	// and the same at any height.
	f.kind = ForceKind::Vortex;
	f.axis = glm::vec3(0.f, 1.f, 0.f);
	const glm::vec3 swirl = f.at(glm::vec3(1.f, 7.f, 0.f));
	CHECK(glm::length(swirl) == doctest::Approx(4.f));
	CHECK(swirl.y == doctest::Approx(0.f));
	CHECK(swirl.x == doctest::Approx(0.f));
	CHECK(f.at(glm::vec3(-1.f, 0.f, 0.f)).z == doctest::Approx(-swirl.z));
}

TEST_CASE("force tracks pull, push and swallow particles")
{
	EmitterParams p = burstOf(EmitterShape::Sphere, 60);
	p.radius.constant = 1.f;
	p.emitFromSurface = true;

	Effect e;
	e.tracks.push_back(forceTrack(ForceKind::Attractor, 5.f));
	{
		const ParticleSystem run = simulated(p, e, 0.3f);
		for (const Particle& pt : run.particles()) CHECK(glm::length(pt.pos) < 0.95f);
	}
	e.tracks[0].as<ForceTrackData>()->kind = ForceKind::Repulser;
	{
		const ParticleSystem run = simulated(p, e, 0.3f);
		for (const Particle& pt : run.particles()) CHECK(glm::length(pt.pos) > 1.05f);
	}

	// Particles that reach the absorb radius are gone.
	e.tracks[0].as<ForceTrackData>()->kind = ForceKind::Attractor;
	e.tracks[0].as<ForceTrackData>()->absorbRadius = 0.2f;
	CHECK(simulated(p, e, 0.3f).particles().size() == 60);
	CHECK(simulated(p, e, 2.f).particles().empty());

	// An emitter can ignore the forces, or feel them less.
	p.forceScale = 0.f;
	const ParticleSystem deaf = simulated(p, e, 2.f);
	REQUIRE(deaf.particles().size() == 60);
	for (const Particle& pt : deaf.particles()) CHECK(glm::length(pt.pos) == doctest::Approx(1.f));

	// Wind blows along the track's own +X, and the envelope scales it.
	Effect w;
	w.tracks.push_back(forceTrack(ForceKind::Wind, 2.f));
	w.tracks[0].transform.rotation.constant = glm::vec3(0.f, 0.f, 90.f);	// +X now points up
	w.tracks[0].weight.constant = 0.5f;
	SimEnvironment env;
	buildEnvironment(w, 1.f, env);
	REQUIRE(env.forces.size() == 1);
	CHECK(glm::distance(env.forces[0].axis, glm::vec3(0.f, 1.f, 0.f)) < 1e-5f);
	CHECK(env.forces[0].strength == doctest::Approx(1.f));
	p.forceScale = 1.f;
	{
		const ParticleSystem run = simulated(p, w, 1.f);
		for (const Particle& pt : run.particles()) CHECK(pt.vel.y == doctest::Approx(1.f).epsilon(0.02));
	}

	// Only enabled tracks whose clip is playing take part; solo does not matter.
	w.tracks[0].start = 2.f;
	buildEnvironment(w, 1.f, env);
	CHECK(env.empty());
	buildEnvironment(w, 2.5f, env);
	CHECK(env.forces.size() == 1);
	w.tracks.push_back(Track{});
	w.tracks[1].solo = true;
	buildEnvironment(w, 2.5f, env);
	CHECK(env.forces.size() == 1);
	w.tracks[0].enabled = false;
	buildEnvironment(w, 2.5f, env);
	CHECK(env.empty());
}

TEST_CASE("collision shapes: distance and bounce")
{
	glm::vec3 n;
	CollisionShape plane;
	CHECK(plane.distance(glm::vec3(3.f, 2.f, 1.f), n) == doctest::Approx(2.f));
	CHECK(n == glm::vec3(0.f, 1.f, 0.f));

	CollisionShape ball;
	ball.shape = ColliderShape::Sphere;
	ball.radius = 1.f;
	ball.toLocal = glm::inverse(glm::scale(glm::translate(glm::mat4(1.f), glm::vec3(0.f, 5.f, 0.f)), glm::vec3(2.f)));
	// twice the size, five up: its surface is two away from its centre
	CHECK(ball.distance(glm::vec3(3.f, 5.f, 0.f), n) == doctest::Approx(1.f));
	CHECK(glm::distance(n, glm::vec3(1.f, 0.f, 0.f)) < 1e-5f);
	ball.inside = true;
	CHECK(ball.distance(glm::vec3(0.f, 5.f, 0.f), n) == doctest::Approx(2.f));
	CHECK(ball.distance(glm::vec3(3.f, 5.f, 0.f), n) == doctest::Approx(-1.f));
	CHECK(glm::distance(n, glm::vec3(-1.f, 0.f, 0.f)) < 1e-5f);

	CollisionShape box;
	box.shape = ColliderShape::Box;
	box.half = glm::vec3(1.f, 2.f, 3.f);
	CHECK(box.distance(glm::vec3(2.f, 0.f, 0.f), n) == doctest::Approx(1.f));
	CHECK(n == glm::vec3(1.f, 0.f, 0.f));
	CHECK(box.distance(glm::vec3(0.f, -1.5f, 0.f), n) == doctest::Approx(-0.5f));
	CHECK(n == glm::vec3(0.f, -1.f, 0.f));
	CHECK(box.distance(glm::vec3(4.f, 6.f, 3.f), n) == doctest::Approx(5.f));	// off a corner edge: 3, 4, 0

	// A ball that sinks into the floor is put back on it and bounced.
	plane.bounce = 0.5f;
	plane.friction = 0.25f;
	glm::vec3 pos(0.f, 0.02f, 0.f), vel(4.f, -2.f, 0.f);
	CHECK(plane.collide(pos, vel, 0.1f) == doctest::Approx(2.f));
	CHECK(pos.y == doctest::Approx(0.1f));
	CHECK(glm::distance(vel, glm::vec3(3.f, 1.f, 0.f)) < 1e-5f);
	// Moving away already: left alone.
	CHECK(plane.collide(pos, vel, 0.1f) == 0.f);
	CHECK(vel.y == doctest::Approx(1.f));
}

TEST_CASE("collider tracks keep particles out, or in")
{
	EmitterParams p = burstOf(EmitterShape::Box, 80);
	p.boxSize.constant = glm::vec3(2.f, 0.f, 2.f);
	p.gravity.constant = glm::vec3(0.f, -9.f, 0.f);
	p.collisionRadius = 0.05f;
	const glm::mat4 above = glm::translate(glm::mat4(1.f), glm::vec3(0.f, 1.f, 0.f));

	Effect e;
	e.tracks.push_back(colliderTrack(ColliderShape::Plane));
	ParticleSystem s = simulated(p, e, 2.f, above);
	REQUIRE(s.particles().size() == 80);
	float highest = 0.f;
	for (const Particle& pt : s.particles()) {
		CHECK(pt.pos.y >= 0.05f - 1e-4f);
		highest = std::max(highest, pt.pos.y);
	}
	CHECK(highest < 1.f);	// each bounce is lower than the last

	// An emitter that does not collide falls through.
	p.collide = false;
	{
		const ParticleSystem run = simulated(p, e, 2.f, above);
		for (const Particle& pt : run.particles()) CHECK(pt.pos.y < -5.f);
	}
	p.collide = true;

	// Emitter-space particles meet the same floor.
	p.worldSpace = false;
	s = simulated(p, e, 2.f, above);
	std::vector<ParticleVisual> seen;
	s.visuals(p, above, seen);
	REQUIRE(seen.size() == 80);
	for (const ParticleVisual& v : seen) CHECK(v.pos.y >= 0.05f - 1e-4f);
	p.worldSpace = true;

	// A hit can cost the particle its life.
	e.tracks[0].as<ColliderTrackData>()->lifeLoss = 1.f;
	CHECK(simulated(p, e, 0.3f, above).particles().size() == 80);
	CHECK(simulated(p, e, 2.f, above).particles().empty());

	// A full loss kills on any touch, even too slow to count as a hit; a
	// partial one lets particles rest on the floor.
	EmitterParams resting = burstOf(EmitterShape::Point, 20);
	resting.collisionRadius = 0.05f;
	const glm::mat4 onFloor = glm::translate(glm::mat4(1.f), glm::vec3(0.f, 0.03f, 0.f));
	CHECK(simulated(resting, e, 0.5f, onFloor).particles().empty());
	e.tracks[0].as<ColliderTrackData>()->lifeLoss = 0.5f;
	CHECK(simulated(resting, e, 0.5f, onFloor).particles().size() == 20);
	e.tracks[0].as<ColliderTrackData>()->lifeLoss = 1.f;

	// Inside a sphere: nothing gets out.
	EmitterParams burst = burstOf(EmitterShape::Point, 80);
	burst.speedMin.constant = burst.speedMax.constant = 3.f;
	Effect jar;
	jar.tracks.push_back(colliderTrack(ColliderShape::Sphere));
	jar.tracks[0].as<ColliderTrackData>()->inside = true;
	{
		const ParticleSystem run = simulated(burst, jar, 2.f);
		for (const Particle& pt : run.particles()) CHECK(glm::length(pt.pos) <= 1.f - 0.03f + 1e-4f);
	}
	jar.tracks[0].enabled = false;
	{
		const ParticleSystem run = simulated(burst, jar, 2.f);
		for (const Particle& pt : run.particles()) CHECK(glm::length(pt.pos) > 5.f);
	}
}

TEST_CASE("mesh surfaces are sampled by area")
{
	EmitSurface surface;
	surface.add(glm::vec3(0.f), glm::vec3(0.f, 0.f, 1.f), glm::vec3(1.f, 0.f, 0.f));			// area 0.5, faces up
	surface.add(glm::vec3(0.f, 5.f, 0.f), glm::vec3(3.f, 5.f, 0.f), glm::vec3(0.f, 5.f, 1.f));	// area 1.5, faces down
	surface.add(glm::vec3(1.f), glm::vec3(1.f), glm::vec3(2.f));								// no area: skipped
	surface.finish();
	REQUIRE(surface.triangles.size() == 2);
	CHECK(surface.cdf.front() == doctest::Approx(0.25f));
	CHECK(surface.cdf.back() == doctest::Approx(1.f));

	glm::vec3 pos, normal;
	surface.sample(0.1f, 0.3f, 0.3f, pos, normal);
	CHECK(pos.y == doctest::Approx(0.f));
	CHECK(glm::distance(normal, glm::vec3(0.f, 1.f, 0.f)) < 1e-5f);
	surface.sample(0.6f, 0.9f, 0.9f, pos, normal);	// folded back into the triangle
	CHECK(pos.y == doctest::Approx(5.f));
	CHECK(pos.x >= 0.f);
	CHECK(pos.z >= 0.f);
	CHECK(pos.x / 3.f + pos.z <= 1.f + 1e-5f);
	CHECK(glm::distance(normal, glm::vec3(0.f, -1.f, 0.f)) < 1e-5f);

	// The mesh shape emits from it, about three times in four from the big triangle.
	EmitterParams p = burstOf(EmitterShape::Mesh, 400);
	p.speedMin.constant = p.speedMax.constant = 1.f;
	ParticleSystem s;
	s.reset(p.seed);
	s.setEmitSurface(std::make_shared<EmitSurface>(surface));
	s.simulateTo(p, 1.f, still);
	int top = 0;
	for (const Particle& pt : s.particles()) {
		// along the triangle's normal
		CHECK(std::abs(pt.vel.y) == doctest::Approx(1.f));
		if (pt.vel.y < 0.f) ++top;
	}
	CHECK(top > 260);
	CHECK(top < 340);

	// Without a surface it emits from the emitter's origin.
	for (const Particle& pt : emitted(burstOf(EmitterShape::Mesh, 20))) CHECK(pt.pos == glm::vec3(0.f));
}

TEST_CASE("mesh particles turn by their orientation")
{
	const glm::vec3 up = glm::normalize(glm::vec3(0.2f, 1.f, 0.1f));
	const glm::vec3 vel(1.f, 2.f, -2.f);
	const glm::vec3 y(0.f, 1.f, 0.f);
	const glm::vec3 z(0.f, 0.f, 1.f);
	for (uint32_t id = 1; id < 20; ++id) {
		const float turn = float(id) * 37.f;
		// along the velocity
		const glm::quat along = meshParticleRotation(ParticleOrient::Velocity, vel, turn, id, up);
		CHECK(glm::distance(along * y, glm::normalize(vel)) < 1e-4f);
		// upright, whatever the velocity
		const glm::quat upright = meshParticleRotation(ParticleOrient::Vertical, vel, turn, id, up);
		CHECK(glm::distance(upright * y, up) < 1e-4f);
		// lying flat: its front faces up and its length is on the ground plane
		const glm::quat flat = meshParticleRotation(ParticleOrient::Horizontal, vel, turn, id, up);
		CHECK(glm::distance(flat * z, up) < 1e-4f);
		CHECK(std::abs(glm::dot(flat * y, up)) < 1e-4f);
		CHECK(glm::length(flat) == doctest::Approx(1.f));
		CHECK(glm::length(meshParticleRotation(ParticleOrient::Camera, vel, turn, id, up)) == doctest::Approx(1.f));
	}
	// straight down, and standing still: still a rotation
	CHECK(glm::distance(meshParticleRotation(ParticleOrient::Velocity, glm::vec3(0.f, -3.f, 0.f), 0.f, 1, up) * y, -y) < 1e-4f);
	CHECK(glm::length(meshParticleRotation(ParticleOrient::Velocity, glm::vec3(0.f), 10.f, 1, up)) == doctest::Approx(1.f));
	// The rotation turns both about the up axis: a quarter turn swings a
	// flat particle's heading by a right angle and leaves its front up.
	const glm::quat flat0 = meshParticleRotation(ParticleOrient::Horizontal, vel, 0.f, 1, up);
	const glm::quat flat90 = meshParticleRotation(ParticleOrient::Horizontal, vel, 90.f, 1, up);
	CHECK(std::abs(glm::dot(flat0 * y, flat90 * y)) < 1e-4f);
	CHECK(glm::distance(flat90 * z, up) < 1e-4f);
	CHECK(glm::distance(meshParticleRotation(ParticleOrient::Vertical, vel, 90.f, 1, up) * y, up) < 1e-4f);
	// With the world's up and no rotation a flat particle lies as a flat
	// sprite does: its top on +X and its right on +Z.
	const glm::quat rest = meshParticleRotation(ParticleOrient::Horizontal, vel, 0.f, 1, y);
	CHECK(glm::distance(rest * y, glm::vec3(1.f, 0.f, 0.f)) < 1e-4f);
	CHECK(glm::distance(rest * glm::vec3(1.f, 0.f, 0.f), z) < 1e-4f);
	// A positive rotation turns it the way it turns the sprite: +X towards -Z.
	CHECK(glm::distance(meshParticleRotation(ParticleOrient::Horizontal, vel, 90.f, 1, y) * y, -z) < 1e-4f);
	// Under an emitter turned upside down both still follow its up axis.
	const glm::quat flatDown = meshParticleRotation(ParticleOrient::Horizontal, vel, 30.f, 1, -y);
	CHECK(glm::distance(flatDown * z, -y) < 1e-4f);
	CHECK(std::abs(glm::dot(flatDown * y, y)) < 1e-4f);
	CHECK(glm::length(flatDown) == doctest::Approx(1.f));
	CHECK(glm::distance(meshParticleRotation(ParticleOrient::Vertical, vel, 30.f, 1, -y) * y, -y) < 1e-4f);
	// Tumbling particles each get an axis of their own.
	CHECK(glm::distance(meshParticleRotation(ParticleOrient::Camera, vel, 90.f, 1, up) * y,
		meshParticleRotation(ParticleOrient::Camera, vel, 90.f, 2, up) * y) > 1e-3f);
}

TEST_CASE("particle visuals: atlas tiles, erosion and repeatable randoms")
{
	for (uint32_t id = 1; id < 200; ++id) {
		const float r = particleRandom(id, 3);
		CHECK(r >= 0.f);
		CHECK(r < 1.f);
		CHECK(r == particleRandom(id, 3));
	}
	CHECK(particleRandom(7, 0) != particleRandom(7, 1));
	CHECK(particleRandom(7, 0) != particleRandom(8, 0));

	EmitterParams p = burstOf(EmitterShape::Point, 50);
	p.lifeMin.constant = p.lifeMax.constant = 2.f;
	p.tilesX = p.tilesY = 4;
	p.erosionOverLife.keys = { { 0.f, 0.f }, { 1.f, 1.f } };
	ParticleSystem s;
	s.reset(p.seed);
	s.simulateTo(p, 1.1f, still);
	std::vector<ParticleVisual> seen;
	// Over life: the atlas plays once from the first tile to the last.
	s.visuals(p, glm::mat4(1.f), seen);
	REQUIRE(seen.size() == 50);
	for (const ParticleVisual& v : seen) {
		CHECK(v.frame == 8.f);	// a little past half way through 16 tiles
		CHECK(v.erosion == doctest::Approx(0.545f).epsilon(0.03));
	}
	// Random: each particle keeps one tile.
	p.flipMode = FlipbookMode::Random;
	std::vector<ParticleVisual> first, later;
	s.visuals(p, glm::mat4(1.f), first);
	s.simulateTo(p, 1.6f, still);
	s.visuals(p, glm::mat4(1.f), later);
	bool varied = false;
	for (size_t i = 0; i < first.size(); ++i) {
		CHECK(first[i].frame == later[i].frame);
		CHECK(first[i].frame >= 0.f);
		CHECK(first[i].frame < 16.f);
		varied = varied || first[i].frame != first[0].frame;
	}
	CHECK(varied);
	// Loop: by age and frame rate, wrapping around.
	p.flipMode = FlipbookMode::Loop;
	p.flipFps = 12.f;
	later.clear();
	s.visuals(p, glm::mat4(1.f), later);	// 1.6 s old: 19 tiles in, so the fourth again
	for (const ParticleVisual& v : later) CHECK(v.frame == 3.f);
}

TEST_CASE("a bake runs with the effect's forces and colliders")
{
	EmitterParams p = burstOf(EmitterShape::Box, 40);
	p.boxSize.constant = glm::vec3(1.f, 0.f, 1.f);
	p.gravity.constant = glm::vec3(0.f, -9.f, 0.f);
	TransformCurves xf;
	xf.position.constant = glm::vec3(0.f, 1.f, 0.f);
	Effect e;
	e.tracks.push_back(colliderTrack(ColliderShape::Plane));

	const BakeCache free = BakeCache::bake(p, xf, 1.5f, 30.f);
	std::vector<ParticleVisual> seen;
	free.sample(1.5f, false, seen);
	REQUIRE(seen.size() == 40);
	for (const ParticleVisual& v : seen) CHECK(v.pos.y < -3.f);

	const BakeCache floored = BakeCache::bake(p, xf, 1.5f, 30.f,
		[&](float t, SimEnvironment& out) { buildEnvironment(e, t, out); });
	seen.clear();
	floored.sample(1.5f, false, seen);
	REQUIRE(seen.size() == 40);
	for (const ParticleVisual& v : seen) CHECK(v.pos.y >= p.collisionRadius - 1e-4f);

	// ... and matches the live simulation.
	const ParticleSystem live = simulated(p, e, 1.5f, xf.eval(0.f));
	std::vector<ParticleVisual> dyn;
	live.visuals(p, xf.eval(0.f), dyn);
	std::sort(dyn.begin(), dyn.end(), [](auto& a, auto& b) { return a.id < b.id; });
	REQUIRE(dyn.size() == seen.size());
	for (size_t i = 0; i < dyn.size(); ++i) CHECK(glm::distance(dyn[i].pos, seen[i].pos) < 1e-5f);
}

TEST_CASE("builtin particle textures have a shape, and the flame flipbook loops")
{
	for (const std::string& name : builtinParticleTextureNames()) {
		CAPTURE(name);
		const ModelImage img = builtinParticleTexture(name);
		REQUIRE(img.width == img.height);
		REQUIRE(img.rgba.size() == size_t(img.width * img.height * 4));
		int clear = 0, solid = 0;
		for (size_t i = 3; i < img.rgba.size(); i += 4) {
			clear += img.rgba[i] < 8;
			solid += img.rgba[i] > 128;
		}
		CHECK(clear > 0);
		CHECK(solid > 0);
	}
	// The step from the last frame back to the first is no bigger than the
	// steps between frames, so a looping flipbook has no seam.
	for (const char* name : { "flames", "tongues" }) {
		CAPTURE(name);
		const ModelImage f = builtinParticleTexture(name);
		const int tile = f.width / 4;
		auto diff = [&](int a, int b) {
			double sum = 0.0;
			for (int y = 0; y < tile; ++y)
				for (int x = 0; x < tile; ++x) {
					auto at = [&](int frame) {
						const int px = (frame % 4) * tile + x, py = (frame / 4) * tile + y;
						return int(f.rgba[size_t(py * f.width + px) * 4 + 3]);
					};
					sum += std::abs(at(a) - at(b));
				}
			return sum;
		};
		double most = 0.0;
		for (int i = 0; i + 1 < 16; ++i) most = std::max(most, diff(i, i + 1));
		CHECK(diff(15, 0) <= most * 1.25);
		CHECK(diff(0, 8) > most);	// and it does move
	}
}


TEST_CASE("emission scales the rate, and a system can take over another's particles")
{
	EmitterParams p;
	p.rate.constant = 100.f;
	p.burstCount = 20;
	p.burstTime = 0.f;
	p.lifeMin.constant = p.lifeMax.constant = 10.f;
	auto still = [](float) { return glm::mat4(1.f); };
	auto none = [](float) { return static_cast<const SimEnvironment*>(nullptr); };
	ParticleSystem plain, full, half, off;
	plain.reset(1);
	full.reset(1);
	half.reset(1);
	off.reset(1);
	plain.simulateTo(p, 1.f, still);
	full.simulateTo(p, 1.f, still, none, [](float) { return 1.f; });
	half.simulateTo(p, 1.f, still, none, [](float) { return 0.5f; });
	off.simulateTo(p, 1.f, still, none, [](float) { return 0.f; });
	// A weight of 1 is the plain simulation, draw for draw.
	REQUIRE(full.particles().size() == plain.particles().size());
	CHECK(full.particles().back().pos == plain.particles().back().pos);
	CHECK(full.particles().size() >= 118);
	CHECK(full.particles().size() <= 121);
	// Bursts fire whole; only the rate is scaled.
	CHECK(off.particles().size() == 20);
	CHECK(half.particles().size() >= 68);
	CHECK(half.particles().size() <= 71);

	// Another system numbered past the first takes over its particles.
	ParticleSystem next;
	next.reset(7, full.nextId() + 1000);
	next.simulateTo(p, 0.5f, still);
	CHECK(next.particles().front().id == full.nextId() + 1000);
	const size_t mine = next.particles().size(), theirs = full.particles().size();
	const uint32_t theirFirst = full.particles().front().id;
	ParticleSystem copy = next, theirCopy = full;
	next.absorb(full, p.maxParticles);
	CHECK(full.particles().empty());
	REQUIRE(next.particles().size() == mine + theirs);
	CHECK(next.particles()[mine].id == theirFirst);
	next.simulateTo(p, 0.6f, still);	// they move on with the new system
	CHECK(next.particles().size() > mine + theirs);

	// Past the emitter's cap, the ones closest to dying go: here the
	// older system's.
	REQUIRE(int(mine) + 10 < p.maxParticles);
	copy.absorb(theirCopy, int(mine) + 10);
	REQUIRE(copy.particles().size() == mine + 10);
	float oldestKept = 0.f;
	for (const Particle& q : copy.particles()) oldestKept = std::max(oldestKept, q.age);
	CHECK(copy.particles()[mine].id != theirFirst);	// the first of theirs was the oldest
	CHECK(oldestKept < 1.f);
}

TEST_CASE("a burst that finds the emitter full waits for room")
{
	EmitterParams p;
	p.rate.constant = 0.f;
	p.burstCount = 10;
	p.burstTime = 0.f;
	p.burstInterval = 0.1f;
	p.maxParticles = 10;
	p.lifeMin.constant = p.lifeMax.constant = 0.25f;
	auto still = [](float) { return glm::mat4(1.f); };
	ParticleSystem s;
	s.reset(3);
	s.simulateTo(p, 0.2f, still);
	CHECK(s.particles().size() == 10);	// the first burst, still alive
	// They die at about 0.27; the bursts due at 0.1 and 0.2 then fire
	// instead of waiting for the one at 0.3.
	s.simulateTo(p, 0.29f, still);
	CHECK(s.particles().size() == 10);
	for (const Particle& q : s.particles()) CHECK(q.age < 0.05f);
}
