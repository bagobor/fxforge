#include "core/particle_solver.h"
#include "core/player.h"
#include "core/serialize.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace fx;

namespace {
	const glm::mat4 kOrigin(1.f);

	CollisionShape floorPlane(float friction = 0.5f)
	{
		CollisionShape c;
		c.shape = ColliderShape::Plane;
		c.bounce = 0.2f;
		c.friction = friction;
		return c;
	}

	/// The inside of a box of half size `half`, standing on y = 0.
	CollisionShape tank(const glm::vec3& half)
	{
		CollisionShape c;
		c.shape = ColliderShape::Box;
		c.half = half;
		c.inside = true;
		c.bounce = 0.f;
		c.friction = 0.1f;
		c.toLocal = glm::mat4(1.f);
		c.toLocal[3] = glm::vec4(0.f, -half.y, 0.f, 1.f);
		return c;
	}

	EmitterParams solvedBurst(ParticleSimulation kind, int count)
	{
		EmitterParams p;
		p.simulation = kind;
		p.physics.radius = 0.05f;
		p.rate = FloatCurve(0.f);
		p.burstCount = count;
		p.burstTime = 0.f;
		p.maxParticles = count;
		p.shape = EmitterShape::Box;
		p.lifeMin = p.lifeMax = FloatCurve(100.f);
		p.speedMin = p.speedMax = FloatCurve(0.f);
		p.gravity = Vec3Curve(glm::vec3(0.f, -9.8f, 0.f));
		p.drag = FloatCurve(0.f);
		return p;
	}

	/// A lattice of resting particles, to start the solver from a known state.
	std::vector<Particle> lattice(int nx, int ny, int nz, float spacing, const glm::vec3& corner)
	{
		std::vector<Particle> out;
		for (int y = 0; y < ny; ++y)
			for (int z = 0; z < nz; ++z)
				for (int x = 0; x < nx; ++x) {
					Particle p;
					p.pos = corner + glm::vec3(x, y, z) * spacing;
					p.life = 100.f;
					p.id = uint32_t(out.size());
					out.push_back(p);
				}
		return out;
	}

	void run(std::vector<Particle>& particles, const EmitterParams& p, const SolverStep& step, int steps)
	{
		ParticleSolver solver;
		for (int i = 0; i < steps; ++i) solver.step(particles, p, step);
	}

	float closest(const std::vector<Particle>& ps)
	{
		float best = 1e9f;
		for (size_t i = 0; i < ps.size(); ++i)
			for (size_t j = i + 1; j < ps.size(); ++j) best = std::min(best, glm::distance(ps[i].pos, ps[j].pos));
		return best;
	}

	float fastest(const std::vector<Particle>& ps)
	{
		float best = 0.f;
		for (const Particle& p : ps) best = std::max(best, glm::length(p.vel));
		return best;
	}

	SolverStep under(std::vector<CollisionShape> colliders)
	{
		SolverStep s;
		s.gravity = glm::vec3(0.f, -9.8f, 0.f);
		s.environment.colliders = std::move(colliders);
		return s;
	}
}

TEST_CASE("dynamic particles stack without sinking into each other or the floor")
{
	EmitterParams p = solvedBurst(ParticleSimulation::Dynamic, 0);
	std::vector<Particle> ps = lattice(1, 4, 1, 0.11f, glm::vec3(0.f, 0.06f, 0.f));
	run(ps, p, under({ tank(glm::vec3(0.05f, 2.f, 0.05f)) }), 180);
	REQUIRE(ps.size() == 4);
	for (int i = 0; i < 4; ++i) CHECK(ps[size_t(i)].pos.y == doctest::Approx(0.05f + 0.1f * float(i)).epsilon(0.05));
	CHECK(fastest(ps) < 0.05f);
}

TEST_CASE("a heap of dynamic particles comes to rest above the floor")
{
	EmitterParams p = solvedBurst(ParticleSimulation::Dynamic, 0);
	std::vector<Particle> ps = lattice(6, 8, 6, 0.105f, glm::vec3(-0.25f, 0.06f, -0.25f));
	for (Particle& q : ps) q.pos += glm::vec3(particleRandom(q.id, 0), 0.f, particleRandom(q.id, 1)) * 0.01f;
	run(ps, p, under({ floorPlane() }), 300);
	REQUIRE(ps.size() == 288);
	float low = 1e9f, high = -1e9f, wide = 0.f;
	for (const Particle& q : ps) {
		low = std::min(low, q.pos.y);
		high = std::max(high, q.pos.y);
		wide = std::max(wide, glm::length(glm::vec2(q.pos.x, q.pos.z)));
	}
	CHECK(low > 0.045f);
	CHECK(high > 0.15f);	// a heap, not one layer
	CHECK(wide < 2.f);
	CHECK(closest(ps) > 0.07f);
	CHECK(fastest(ps) < 0.4f);
}

TEST_CASE("friction holds a steeper heap")
{
	auto spread = [](float friction) {
		EmitterParams p = solvedBurst(ParticleSimulation::Dynamic, 0);
		p.physics.friction = friction;
		std::vector<Particle> ps = lattice(4, 12, 4, 0.102f, glm::vec3(-0.15f, 0.06f, -0.15f));
		for (Particle& q : ps) q.pos += glm::vec3(particleRandom(q.id, 0), 0.f, particleRandom(q.id, 1)) * 0.01f;
		run(ps, p, under({ floorPlane(friction) }), 180);
		float sum = 0.f;
		for (const Particle& q : ps) sum += glm::length(glm::vec2(q.pos.x, q.pos.z));
		return sum / float(ps.size());
	};
	CHECK(spread(0.8f) < spread(0.f) * 0.8f);
}

TEST_CASE("a fluid settles level in a tank and keeps its volume")
{
	EmitterParams p = solvedBurst(ParticleSimulation::Fluid, 0);
	// A column in one half of the tank: it has to run into the other.
	std::vector<Particle> ps = lattice(6, 12, 8, 0.1f, glm::vec3(-0.55f, 0.06f, -0.35f));
	const SolverStep step = under({ tank(glm::vec3(0.6f, 2.f, 0.4f)) });
	run(ps, p, step, 480);
	REQUIRE(ps.size() == 576);
	float left = 0.f, right = 0.f;
	int onLeft = 0;
	std::vector<float> heights;
	for (const Particle& q : ps) {
		CHECK(std::abs(q.pos.x) < 0.56f);
		CHECK(q.pos.y > 0.04f);
		heights.push_back(q.pos.y);
		(q.pos.x < 0.f ? left : right) += q.pos.y;
		onLeft += q.pos.x < 0.f;
	}
	CHECK(onLeft > 230);
	CHECK(onLeft < 346);
	CHECK(left / float(onLeft) == doctest::Approx(right / float(576 - onLeft)).epsilon(0.15));
	// 576 cubes of 0.1 fill a 1.2 x 0.8 tank to 0.6.
	std::sort(heights.begin(), heights.end());
	CHECK(heights[heights.size() * 95 / 100] > 0.42f);
	CHECK(heights[heights.size() * 95 / 100] < 0.75f);
}

TEST_CASE("viscosity evens out the speeds in a fluid")
{
	auto shear = [](float viscosity) {
		EmitterParams p = solvedBurst(ParticleSimulation::Fluid, 0);
		p.physics.viscosity = viscosity;
		std::vector<Particle> ps = lattice(8, 8, 4, 0.1f, glm::vec3(0.f));
		for (Particle& q : ps) q.vel.x = q.pos.y > 0.35f ? 1.f : -1.f;
		SolverStep still;
		run(ps, p, still, 15);
		float sum = 0.f;
		for (const Particle& q : ps) sum += std::abs(q.vel.x);
		return sum / float(ps.size());
	};
	CHECK(shear(0.9f) < shear(0.f) * 0.8f);
}

TEST_CASE("surface tension draws a loose fluid together")
{
	auto size = [](float cohesion) {
		EmitterParams p = solvedBurst(ParticleSimulation::Fluid, 0);
		p.physics.cohesion = cohesion;
		std::vector<Particle> ps = lattice(5, 5, 5, 0.14f, glm::vec3(-0.28f));
		SolverStep still;
		run(ps, p, still, 90);
		float sum = 0.f;
		for (const Particle& q : ps) sum += glm::length(q.pos);
		return sum / float(ps.size());
	};
	CHECK(size(1.f) < size(0.f) * 0.95f);
}

TEST_CASE("solved particles obey every collider shape")
{
	for (ParticleSimulation kind : { ParticleSimulation::Dynamic, ParticleSimulation::Fluid }) {
		CollisionShape ball;
		ball.shape = ColliderShape::Sphere;
		ball.radius = 0.4f;
		ball.toLocal = glm::mat4(1.f);
		ball.toLocal[3] = glm::vec4(0.f, -0.4f, 0.f, 1.f);
		EmitterParams p = solvedBurst(kind, 0);
		std::vector<Particle> ps = lattice(5, 5, 5, 0.1f, glm::vec3(-0.2f, 1.f, -0.2f));
		run(ps, p, under({ floorPlane(), ball }), 120);
		REQUIRE(ps.size() == 125);
		for (const Particle& q : ps) {
			CHECK(q.pos.y > 0.045f);
			CHECK(glm::distance(q.pos, glm::vec3(0.f, 0.4f, 0.f)) > 0.44f);
		}
		// With collisions off they fall through both.
		p.collide = false;
		ps = lattice(5, 5, 5, 0.1f, glm::vec3(-0.2f, 1.f, -0.2f));
		run(ps, p, under({ floorPlane(), ball }), 120);
		for (const Particle& q : ps) CHECK(q.pos.y < 0.f);
	}
}

TEST_CASE("a collider that takes a whole life kills solved particles on touch")
{
	CollisionShape drain = floorPlane();
	drain.lifeLoss = 1.f;
	EmitterParams p = solvedBurst(ParticleSimulation::Fluid, 0);
	std::vector<Particle> ps = lattice(4, 2, 4, 0.1f, glm::vec3(0.f, 0.3f, 0.f));
	run(ps, p, under({ drain }), 120);
	CHECK(ps.empty());
}

TEST_CASE("a fast ball knocks a resting one on")
{
	EmitterParams p = solvedBurst(ParticleSimulation::Dynamic, 0);
	std::vector<Particle> ps = lattice(2, 1, 1, 0.3f, glm::vec3(0.f));
	ps[0].vel.x = 6.f;
	SolverStep still;
	run(ps, p, still, 20);
	CHECK(ps[1].vel.x > 2.f);
	CHECK(ps[0].vel.x < 4.f);
	CHECK(ps[0].vel.x + ps[1].vel.x == doctest::Approx(6.f).epsilon(0.1));
}

TEST_CASE("solved particles born in one place ease apart")
{
	for (ParticleSimulation kind : { ParticleSimulation::Dynamic, ParticleSimulation::Fluid }) {
		EmitterParams p = solvedBurst(kind, 0);
		std::vector<Particle> ps = lattice(5, 5, 5, 0.f, glm::vec3(0.f, 1.f, 0.f));
		SolverStep still;
		run(ps, p, still, 60);
		REQUIRE(ps.size() == 125);
		for (const Particle& q : ps) {
			REQUIRE(std::isfinite(q.pos.x));
			CHECK(glm::distance(q.pos, glm::vec3(0.f, 1.f, 0.f)) < 1.5f);
		}
	}
}

TEST_CASE("a crowd in one place takes a bounded number of neighbours and stays finite")
{
	for (const ParticleSimulation kind : { ParticleSimulation::Fluid, ParticleSimulation::Dynamic }) {
		const EmitterParams p = solvedBurst(kind, 3000);
		std::vector<Particle> crowd = lattice(3000, 1, 1, 0.f, glm::vec3(0.f));
		run(crowd, p, SolverStep{}, 2);
		CHECK(crowd.size() == 3000);
		CHECK(std::all_of(crowd.begin(), crowd.end(), [](const Particle& q) { return glm::length(q.pos) < 10.f; }));
	}
}

TEST_CASE("particles that leave the world or have no place die, and the others go on")
{
	const float nan = std::nanf("");
	for (const ParticleSimulation kind : { ParticleSimulation::Fluid, ParticleSimulation::Dynamic }) {
		const EmitterParams p = solvedBurst(kind, 14);
		std::vector<Particle> some = lattice(3, 3, 1, 0.1f, glm::vec3(0.f));
		std::vector<Particle> lost = lattice(5, 1, 1, 0.1f, glm::vec3(0.f));
		lost[0].pos.x = nan;
		lost[1].vel.y = nan;
		lost[2].vel.z = 1e30f;
		lost[3].pos.y = 2e8f;
		lost[4].vel.x = INFINITY;
		some.insert(some.begin() + 4, lost.begin(), lost.end());
		run(some, p, SolverStep{}, 3);
		CHECK(some.size() == 9);
		CHECK(std::all_of(some.begin(), some.end(), [](const Particle& q) { return glm::length(q.pos) < 10.f; }));
	}
}

TEST_CASE("a solved simulation repeats itself, whatever the frames it was stepped in")
{
	for (ParticleSimulation kind : { ParticleSimulation::Dynamic, ParticleSimulation::Fluid }) {
		EmitterParams p = solvedBurst(kind, 100);
		p.rate = FloatCurve(200.f);
		p.maxParticles = 400;
		p.lifeMin = FloatCurve(0.5f);
		p.lifeMax = FloatCurve(1.f);
		SimEnvironment env;
		env.colliders.push_back(floorPlane());
		auto emitter = [](float) { return kOrigin; };
		auto around = [&](float) { return static_cast<const SimEnvironment*>(&env); };
		ParticleSystem a, b;
		a.reset(p.seed);
		b.reset(p.seed);
		a.simulateTo(p, 1.5f, emitter, around);
		for (int i = 1; i <= 45; ++i) b.simulateTo(p, 1.5f * float(i) / 45.f, emitter, around);
		REQUIRE(a.particles().size() == b.particles().size());
		CHECK(a.particles().size() > 100);
		for (size_t i = 0; i < a.particles().size(); ++i) CHECK(a.particles()[i].pos == b.particles()[i].pos);
	}
}

TEST_CASE("a streamed simulation emits what the solved one does, into free slots")
{
	EmitterParams p = solvedBurst(ParticleSimulation::Dynamic, 40);
	p.rate = FloatCurve(300.f);
	p.maxParticles = 120;
	p.lifeMin = FloatCurve(0.2f);
	p.lifeMax = FloatCurve(0.4f);
	auto emitter = [](float) { return kOrigin; };
	ParticleSystem here, there;
	there.setStreamed(true);
	here.reset(p.seed);
	there.reset(p.seed);
	here.simulateTo(p, 1.f, emitter);
	there.simulateTo(p, 1.f, emitter);
	REQUIRE(bool(there.stream()));
	CHECK(!here.stream());
	CHECK(there.particles().size() == here.particles().size());
	CHECK(there.nextId() == here.nextId());
	CHECK(there.stream()->steps.size() == 60);

	// Replay the slots: a birth never lands on a living particle.
	std::vector<float> until(size_t(p.maxParticles), -1.f);
	size_t born = 0;
	for (const SolverStep& s : there.stream()->steps) {
		CHECK(s.slots <= uint32_t(p.maxParticles));
		for (const Particle& q : s.spawns) {
			REQUIRE(q.slot < s.slots);
			CHECK(until[q.slot] <= s.time + 1e-4f);
			until[q.slot] = s.time + q.life - q.age;
			++born;
		}
	}
	CHECK(born == size_t(there.nextId() - ParticleSystem().nextId()));
	std::vector<ParticleVisual> drawn;
	there.visuals(p, kOrigin, drawn);
	CHECK(drawn.empty());
}

TEST_CASE("simulation settings survive a file, and free emitters' files don't mention them")
{
	Effect e;
	Track t;
	t.id = 1;
	ParticleTrackData d;
	d.emitter = solvedBurst(ParticleSimulation::Fluid, 10);
	d.emitter.physics.viscosity = 0.7f;
	d.emitter.physics.cohesion = 0.3f;
	d.emitter.physics.substeps = 3;
	d.emitter.physics.surface = true;
	d.emitter.physics.smoothing = 0.8f;
	t.data = d;
	e.tracks.push_back(t);
	const std::string text = saveEffectString(e);
	Effect back;
	std::string err;
	REQUIRE(loadEffectString(text, back, err));
	CHECK(back.tracks[0].as<ParticleTrackData>()->emitter == d.emitter);

	e.tracks[0].data = ParticleTrackData();
	CHECK(saveEffectString(e).find("physics") == std::string::npos);
}

TEST_CASE("an added simulated track is ready to land on a collider")
{
	for (const ParticleSimulation kind : { ParticleSimulation::Dynamic, ParticleSimulation::Fluid }) {
		Effect e;
		e.duration = 3.f;
		Track& t = e.addParticles(kind, "");
		CHECK(t.name.rfind(toString(kind), 0) == 0);
		CHECK((t.as<ParticleTrackData>()->emitter.simulation == kind));
		t.transform.position = Vec3Curve(glm::vec3(0.f, 1.f, 0.f));
		e.addTrack(TrackType::Collider, "floor");

		AssetCache assets;
		EffectPlayer player;
		player.bind(&e, &assets);
		player.seek(2.5f);
		RenderList list;
		player.collect(list);
		REQUIRE(list.particles.size() > 50);
		float lowest = 1e9f;
		for (const ParticleVisual& p : list.particles) lowest = std::min(lowest, p.pos.y);
		CHECK(lowest > -0.01f);
		CHECK(lowest < 0.1f);
	}
	Effect e, plain;
	CHECK(e.addParticles(ParticleSimulation::Free, "").as<ParticleTrackData>()->emitter
		== plain.addTrack(TrackType::Particles, "").as<ParticleTrackData>()->emitter);
}
