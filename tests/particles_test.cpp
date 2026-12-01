#include <doctest/doctest.h>

#include <limits>

#include "core/bake.h"
#include "core/particles.h"

#include <cstdio>
#include <filesystem>

using namespace fx;

namespace {
	EmitterParams emitter()
	{
		EmitterParams p;
		p.rate = 120.f;
		p.burstCount = 25;
		p.turbulence = 1.f;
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
	p.rate = 0.f;
	p.burstCount = 50;
	p.burstTime = 0.5f;
	p.lifeMin = p.lifeMax = 10.f;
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
	p.rate = std::numeric_limits<float>::max();
	p.maxParticles = 100;
	p.lifeMin = p.lifeMax = 10.f;
	ParticleSystem s;
	s.reset(1);
	auto still = [](float) { return glm::mat4(1.f); };
	s.simulateTo(p, 1.f, still);
	CHECK(s.particles().size() == 100);
}
