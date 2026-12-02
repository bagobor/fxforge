#include <doctest/doctest.h>

#include <algorithm>

#include "core/player.h"
#include "core/serialize.h"

#include <cstdio>
#include <filesystem>

using namespace fx;

namespace {
	Effect eventsEffect()
	{
		Effect e;
		e.duration = 2.f;
		e.loop = true;
		Track& t = e.addTrack(TrackType::Events);
		t.start = 0.5f;
		t.end = 2.f;
		auto& ev = t.as<EventTrackData>()->events;
		ev = { { 0.f, "a", "" }, { 1.f, "b", "x=1" }, { 1.6f, "late", "" } };	// "late" falls after the clip end
		return e;
	}
}

TEST_CASE("events fire once as playback crosses them, across loops")
{
	Effect e = eventsEffect();
	EffectPlayer player;
	player.bind(&e, nullptr);
	std::vector<std::string> fired;
	player.setEventHandler([&](const FiredEvent& f) { fired.push_back(f.name + "@" + std::to_string(int(f.time * 10))); });
	player.play();
	for (int i = 0; i < 100; ++i) player.advance(0.05f);	// 5 s = 2.5 laps
	REQUIRE(fired.size() == 5);
	CHECK(fired[0] == "a@5");
	CHECK(fired[1] == "b@15");
	CHECK(fired[2] == "a@5");
	CHECK(player.time() == doctest::Approx(1.f).epsilon(0.001));

	fired.clear();
	player.seek(1.4f);	// seeking fires nothing
	CHECK(fired.empty());
	player.advance(0.2f);
	CHECK(fired.size() == 1);

	// Muted (disabled) tracks fire nothing; non-looping effects stop at the end.
	fired.clear();
	e.loop = false;
	player.seek(0.f);
	player.advance(5.f);
	CHECK(fired.size() == 2);
	CHECK_FALSE(player.playing());
	CHECK(player.time() == doctest::Approx(2.f));
	e.tracks[0].enabled = false;
	player.play();
	player.advance(5.f);
	CHECK(fired.size() == 2);
}

TEST_CASE("collect: particles, meshes and baked caches")
{
	const std::string samples = FXFORGE_SAMPLES_DIR;
	Effect e;
	std::string error;
	REQUIRE_MESSAGE(loadEffect(samples + "/effects/arcane_burst.fxeffect", e, error), error);
	AssetCache assets;
	assets.setBaseDir(samples + "/effects");
	EffectPlayer player;
	player.bind(&e, &assets);
	player.seek(1.f);
	RenderList list;
	player.collect(list);
	CHECK(player.problems().empty());
	CHECK(list.meshes.size() == 2);
	CHECK(list.batches.size() >= 3);
	CHECK(player.particleCount() > 100);
	CHECK(list.particles.size() == player.particleCount());

	// Skinned meshes add joint palettes.
	Effect t;
	REQUIRE(loadEffect(samples + "/effects/tentacle_summon.fxeffect", t, error));
	player.bind(&t, &assets);
	player.seek(1.f);
	list.clear();
	player.collect(list);
	REQUIRE(list.meshes.size() == 3);
	CHECK(list.joints.size() == 15);
	CHECK(list.meshes[0].nodes[0].jointCount == 5);

	// Same time, same picture.
	RenderList again;
	player.seek(0.3f);
	player.collect(again);
	player.seek(1.f);
	again.clear();
	player.collect(again);
	REQUIRE(again.particles.size() == list.particles.size());
	CHECK(again.particles.back().pos == list.particles.back().pos);

	// Bake a particle track and play it back from the cache.
	Track& sparks = e.tracks[2];
	REQUIRE((sparks.type() == TrackType::Particles));
	const std::string path = (std::filesystem::temp_directory_path() / "fxforge_player.fxbake").string();
	player.bind(&e, &assets);
	player.seek(1.f);
	list.clear();
	player.collect(list);
	const size_t dynamicCount = list.batches[1].count;
	REQUIRE(bakeTrack(sparks, path, path, error));
	CHECK((sparks.type() == TrackType::BakedParticles));
	list.clear();
	player.collect(list);
	CHECK(player.problems().empty());
	CHECK(list.batches[1].count == dynamicCount);
	REQUIRE(unbakeTrack(sparks));
	CHECK((sparks.type() == TrackType::Particles));
	std::remove(path.c_str());
}

TEST_CASE("forces and colliders shape the particles of every track")
{
	const std::string samples = FXFORGE_SAMPLES_DIR;
	Effect e;
	std::string error;
	REQUIRE_MESSAGE(loadEffect(samples + "/effects/gravity_well.fxeffect", e, error), error);
	AssetCache assets;
	assets.setBaseDir(samples + "/effects");
	EffectPlayer player;
	player.bind(&e, &assets);
	player.seek(3.f);
	RenderList list;
	player.collect(list);
	CHECK(player.problems().empty());
	CHECK(list.meshes.size() == 1);	// forces and colliders draw nothing
	REQUIRE(list.batches.size() == 6);
	CHECK(player.particleCount() > 300);

	// The first particle track draws a model per particle; the rest are sprites.
	const ParticleBatch& shards = list.batches[0];
	REQUIRE(shards.mesh);
	CHECK(shards.count > 10);
	for (size_t i = 1; i < list.batches.size(); ++i) CHECK_FALSE(list.batches[i].mesh);
	auto lowest = [&](const RenderList& l) {
		float y = 100.f;
		for (size_t i = 0; i < l.batches[0].count; ++i) y = std::min(y, l.particles[l.batches[0].first + i].pos.y);
		return y;
	};
	CHECK(lowest(list) >= 0.f);	// they land on the floor collider

	// Each batch carries its track's look.
	bool atlas = false, upright = false, cutout = false, rim = false;
	for (const ParticleBatch& b : list.batches) {
		atlas = atlas || b.tilesX * b.tilesY > 1;
		upright = upright || b.orient == ParticleOrient::Vertical;
		cutout = cutout || b.blend == BlendMode::Cutout;
		rim = rim || b.shading == ParticleShading::Rim;
	}
	CHECK(atlas);
	CHECK(upright);
	CHECK(cutout);
	CHECK(rim);

	// Editing a collider re-runs the simulations: without the floor they fall through.
	Track* floor = nullptr;
	for (Track& t : e.tracks)
		if (const auto* c = t.as<ColliderTrackData>(); c && c->shape == ColliderShape::Plane) floor = &t;
	REQUIRE(floor);
	floor->enabled = false;
	RenderList fallen;
	player.collect(fallen);
	REQUIRE(fallen.batches.size() == 6);
	CHECK(lowest(fallen) < -0.5f);
	floor->enabled = true;

	// Moving a clip re-runs it against the affectors at its new times: the
	// player that saw it before matches a fresh one.
	// The forces ramp in over the clip, so when it plays changes what it meets.
	std::vector<std::pair<Track*, float>> ramps;
	for (Track& t : e.tracks)
		if (t.as<ForceTrackData>()) {
			ramps.emplace_back(&t, t.fadeIn);
			t.fadeIn = 3.f;
		}
	REQUIRE_FALSE(ramps.empty());
	player.seek(3.f);
	RenderList before;
	player.collect(before);
	for (Track& t : e.tracks)
		if (t.type() == TrackType::Particles) t.start += 0.5f;
	player.seek(3.5f);
	RenderList moved, fresh;
	player.collect(moved);
	EffectPlayer other;
	other.bind(&e, &assets);
	other.seek(3.5f);
	other.collect(fresh);
	REQUIRE(moved.particles.size() == fresh.particles.size());
	size_t differ = 0;
	for (size_t i = 0; i < moved.particles.size(); ++i) differ += moved.particles[i].pos != fresh.particles[i].pos;
	CHECK(differ == 0);
	for (Track& t : e.tracks)
		if (t.type() == TrackType::Particles) t.start -= 0.5f;
	for (auto& [t, fade] : ramps) t->fadeIn = fade;
	player.seek(3.f);

	// A mesh-shaped emitter with no mesh to emit from does not bake.
	{
		Track broken = e.tracks[1];
		auto* p = broken.as<ParticleTrackData>();
		REQUIRE(p);
		p->emitter.shape = EmitterShape::Mesh;
		p->emitter.shapeMesh = "no_such_mesh.glb";
		const std::string nowhere = (std::filesystem::temp_directory_path() / "fxforge_broken.fxbake").string();
		CHECK_FALSE(bakeTrack(broken, nowhere, nowhere, error, &e, &assets));
		CHECK_FALSE(error.empty());
		CHECK((broken.type() == TrackType::Particles));
		error.clear();
	}

	// A bake made with the effect meets the same floor, and plays back the
	// same number of particles.
	Track& track = e.tracks[1];
	REQUIRE((track.type() == TrackType::Particles));
	const std::string path = (std::filesystem::temp_directory_path() / "fxforge_well.fxbake").string();
	REQUIRE(bakeTrack(track, path, path, error, &e, &assets));
	RenderList baked;
	player.collect(baked);
	CHECK(player.problems().empty());
	REQUIRE(baked.batches.size() == 6);
	CHECK(baked.batches[0].count == shards.count);
	CHECK(baked.batches[0].mesh);	// the look still comes from the source emitter
	CHECK(lowest(baked) >= 0.f);
	std::remove(path.c_str());
}

TEST_CASE("bakes from before particles had atlas tiles still play")
{
	const std::string samples = FXFORGE_SAMPLES_DIR;
	Effect e;
	std::string error;
	REQUIRE_MESSAGE(loadEffect(samples + "/effects/fire_fountain.fxeffect", e, error), error);
	AssetCache assets;
	assets.setBaseDir(samples + "/effects");
	EffectPlayer player;
	player.bind(&e, &assets);
	player.seek(0.8f);
	RenderList list;
	player.collect(list);
	CHECK(player.problems().empty());
	bool baked = false;
	for (const Track& t : e.tracks) baked = baked || t.type() == TrackType::BakedParticles;
	CHECK(baked);
	REQUIRE_FALSE(list.batches.empty());
	for (const ParticleBatch& b : list.batches) CHECK(b.count > 0);
}

TEST_CASE("looping stages hold until the next stage is asked for")
{
	Effect e = eventsEffect();	// events a@0.5, b@1.5 over 2 s
	e.loop = false;
	e.stages = { { "intro", 0.f, false }, { "hold", 1.f, true }, { "out", 1.8f, false } };
	CHECK(e.stageAt(0.5f) == 0);
	CHECK(e.stageAt(1.f) == 1);
	CHECK(e.stageEnd(1) == doctest::Approx(1.8f));
	CHECK(e.stageEnd(2) == doctest::Approx(2.f));

	EffectPlayer player;
	player.bind(&e, nullptr);
	std::vector<std::string> fired;
	player.setEventHandler([&](const FiredEvent& f) { fired.push_back(f.name); });
	player.play();
	for (int i = 0; i < 200; ++i) player.advance(0.05f);	// 10 s: well past the effect's end
	CHECK(player.playing());
	CHECK(player.stage() == 1);
	CHECK(player.time() >= 1.f);
	CHECK(player.time() < 1.8f);
	// "a" once, then "b" once per lap of the held stage (8 laps of 0.8 s, give or take one).
	REQUIRE(fired.size() >= 9);
	CHECK(fired[0] == "a");
	CHECK(std::count(fired.begin(), fired.end(), "b") == long(fired.size()) - 1);

	fired.clear();
	CHECK(player.nextStage());
	CHECK(player.stage() == 2);
	CHECK(player.time() == doctest::Approx(1.8f));
	CHECK_FALSE(player.nextStage());	// the last one
	player.advance(1.f);
	CHECK_FALSE(player.playing());	// not looping: it stops at its end
	CHECK(fired.empty());

	// Before the first stage, the next one is the first.
	e.stages[0].start = 0.3f;
	player.seek(0.1f);
	CHECK(player.stage() == -1);
	CHECK(player.nextStage());
	CHECK(player.time() == doctest::Approx(0.3f));
	player.seekStage(1);
	CHECK(player.time() == doctest::Approx(1.f));
}

TEST_CASE("particles carry on when a looping stage goes round")
{
	Effect e;
	e.duration = 3.f;
	e.loop = false;
	Track& t = e.addTrack(TrackType::Particles);
	t.start = 0.f;
	t.end = 3.f;
	auto* p = t.as<ParticleTrackData>();
	p->emitter.rate = FloatCurve(40.f);
	p->emitter.lifeMin = p->emitter.lifeMax = FloatCurve(2.f);
	p->emitter.burstCount = 25;
	p->emitter.burstTime = 0.5f;
	e.stages = { { "start", 0.f, false }, { "hold", 0.5f, true }, { "end", 1.f, false } };

	EffectPlayer player;
	player.bind(&e, nullptr);
	player.play();
	RenderList list;
	auto ids = [&] {
		std::vector<uint32_t> out;
		for (const ParticleVisual& v : list.particles) out.push_back(v.id);
		return out;
	};
	for (int i = 0; i < 54; ++i) {	// 0.9 s: once round the held stage
		player.advance(1.f / 60.f);
		list.clear();
		player.collect(list);
	}
	const std::vector<uint32_t> before = ids();
	for (int i = 0; i < 12; ++i) {	// past 1.0: round again to 0.5
		player.advance(1.f / 60.f);
		list.clear();
		player.collect(list);
	}
	CHECK(player.stage() == 1);
	CHECK(player.time() < 0.75f);
	// The particles from before the lap are still there, and the burst at the
	// stage's start fired again: 2 bursts plus the rate.
	const std::vector<uint32_t> after = ids();
	size_t kept = 0;
	for (uint32_t id : before) kept += std::find(after.begin(), after.end(), id) != after.end();
	CHECK(kept == before.size());
	CHECK(after.size() > before.size() + 25);

	// Moving on keeps them too.
	CHECK(player.nextStage());
	list.clear();
	player.collect(list);
	const std::vector<uint32_t> moved = ids();
	size_t still = 0;
	for (uint32_t id : after) still += std::find(moved.begin(), moved.end(), id) != moved.end();
	CHECK(still == after.size());
}
