#include <doctest/doctest.h>

#include <algorithm>
#include <limits>

#include "core/player.h"
#include "core/serialize.h"

#include <glm/gtc/matrix_transform.hpp>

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

TEST_CASE("preloadMeshes lists every enabled mesh track, playing or not")
{
	const std::string samples = FXFORGE_SAMPLES_DIR;
	Effect e;
	std::string error;
	REQUIRE_MESSAGE(loadEffect(samples + "/effects/tentacle_summon.fxeffect", e, error), error);
	AssetCache assets;
	assets.setBaseDir(samples + "/effects");
	EffectPlayer player;
	player.bind(&e, &assets);

	// Before the later tentacles start, collect() has fewer of them.
	player.seek(0.f);
	RenderList now;
	player.collect(now);
	RenderList all;
	player.preloadMeshes(all);
	REQUIRE(all.meshes.size() == 3);
	CHECK(now.meshes.size() < all.meshes.size());
	CHECK(all.joints.empty());
	for (const MeshDraw& md : all.meshes) {
		REQUIRE(md.model);
		REQUIRE(!md.nodes.empty());
		CHECK(md.tint == glm::vec4(1.f));
		for (const MeshNodeDraw& nd : md.nodes) {
			CHECK(nd.mesh >= 0);
			// skinned, so marked as such, with no palette
			CHECK(nd.jointOffset == 0);
			CHECK(nd.jointCount == 0);
		}
	}

	// A disabled track is left out.
	e.tracks[1].enabled = false;
	all.clear();
	player.preloadMeshes(all);
	CHECK(all.meshes.size() == 2);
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

TEST_CASE("a crossfaded loop overlaps its laps, and events fire once a lap")
{
	Effect e;
	e.duration = 3.f;
	e.loop = false;
	Track& t = e.addTrack(TrackType::Events);
	t.start = 0.f;
	t.end = 3.f;
	t.as<EventTrackData>()->events = { { 1.05f, "s", "" }, { 1.4f, "m", "" }, { 1.7f, "e", "" } };
	e.stages = { { "intro", 0.f, false }, { "hold", 1.f, true }, { "out", 1.8f, false } };
	e.stages[1].crossfade = 5.f;
	CHECK(e.stageCrossfade(1) == doctest::Approx(0.4f));	// at most half a lap
	e.stages[1].crossfade = 0.2f;
	CHECK(e.stageCrossfade(1) == doctest::Approx(0.2f));
	e.stages[0].crossfade = 0.2f;
	CHECK(e.stageCrossfade(0) == 0.f);	// it does not loop
	CHECK(e.effectCrossfade() == 0.f);

	EffectPlayer player;
	player.bind(&e, nullptr);
	std::vector<std::string> fired;
	player.setEventHandler([&](const FiredEvent& f) { fired.push_back(f.name); });
	player.play();
	int fading = 0;
	for (int i = 0; i < 600; ++i) {	// 10 s
		player.advance(1.f / 60.f);
		if (player.crossfading()) {
			++fading;
			CHECK(player.time() >= 1.6f - 1e-4f);
			CHECK(player.time() < 1.8f);
			CHECK(player.crossfadeTime() == doctest::Approx(player.time() - 0.6f).epsilon(1e-4));
		} else {
			CHECK(player.time() < 1.6f + 1e-4f);
		}
	}
	CHECK(fading > 100);	// a third of each 0.6 s lap
	CHECK(player.stage() == 1);
	// Laps of 0.8 - 0.2 s: each event once a lap, the ones in the overlap
	// too (the start's from the lap fading in, the end's from the one ending).
	const auto count = [&](const char* name) { return long(std::count(fired.begin(), fired.end(), name)); };
	CHECK(count("m") >= 14);
	CHECK(std::abs(count("s") - count("m")) <= 1);
	CHECK(std::abs(count("e") - count("m")) <= 1);

	// Moving on during the overlap ends it.
	while (!player.crossfading()) player.advance(1.f / 60.f);
	CHECK(player.nextStage());
	CHECK_FALSE(player.crossfading());
	CHECK(player.time() == doctest::Approx(1.8f));
}

TEST_CASE("particles hand over through a crossfaded loop")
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
	e.stages[1].crossfade = 0.2f;

	EffectPlayer player;
	player.bind(&e, nullptr);
	player.play();
	RenderList list;
	auto ids = [&] {
		std::vector<uint32_t> out;
		for (const ParticleVisual& v : list.particles) out.push_back(v.id);
		return out;
	};
	auto frames = [&](int n) {
		for (int i = 0; i < n; ++i) {
			player.advance(1.f / 60.f);
			list.clear();
			player.collect(list);
		}
	};
	frames(51);	// 0.85 s: 0.05 into the overlap
	REQUIRE(player.crossfading());
	REQUIRE(list.batches.size() == 2);	// the lap ending and the one starting
	CHECK(list.batches[0].count > 25 + 10);
	CHECK(list.batches[1].count >= 25);	// the new lap's burst, whole
	CHECK(list.batches[1].count < 25 + 3);	// its rate has only begun
	std::vector<uint32_t> mid = ids();
	std::sort(mid.begin(), mid.end());
	CHECK(std::adjacent_find(mid.begin(), mid.end()) == mid.end());	// no id twice

	frames(12);	// past 1.0: the new lap carries on from 0.7
	CHECK_FALSE(player.crossfading());
	CHECK(player.stage() == 1);
	CHECK(player.time() > 0.7f);
	CHECK(player.time() < 0.8f);
	REQUIRE(list.batches.size() == 1);
	const std::vector<uint32_t> after = ids();
	size_t kept = 0;
	for (uint32_t id : mid) kept += std::find(after.begin(), after.end(), id) != after.end();
	CHECK(kept == mid.size());
	// Only one burst a lap: the one the new lap fired.
	CHECK(after.size() < mid.size() + 25);

	// Moving on in the middle of an overlap keeps both laps' particles.
	frames(10);
	while (!player.crossfading()) frames(1);
	frames(3);
	const std::vector<uint32_t> both = ids();
	REQUIRE(player.nextStage());
	list.clear();
	player.collect(list);
	REQUIRE(list.batches.size() == 1);
	const std::vector<uint32_t> moved = ids();
	size_t still = 0;
	for (uint32_t id : both) still += std::find(moved.begin(), moved.end(), id) != moved.end();
	CHECK(still == both.size());
}

TEST_CASE("a crossfaded effect loop keeps its particles and blends its meshes")
{
	const std::string samples = FXFORGE_SAMPLES_DIR;
	Effect e;
	std::string error;
	REQUIRE_MESSAGE(loadEffect(samples + "/effects/arcane_burst.fxeffect", e, error), error);
	REQUIRE(e.loop);
	e.loopCrossfade = 0.3f;
	CHECK(e.effectCrossfade() == doctest::Approx(0.3f));
	AssetCache assets;
	assets.setBaseDir(samples + "/effects");
	EffectPlayer player;
	player.bind(&e, &assets);
	player.seek(2.6f);
	player.play();
	RenderList list;
	for (int i = 0; i < 15; ++i) {	// to 2.85: halfway through the overlap
		player.advance(1.f / 60.f);
		list.clear();
		player.collect(list);
	}
	REQUIRE(player.crossfading());
	CHECK(player.crossfadeTime() == doctest::Approx(0.15f).epsilon(1e-3));
	// "crystals" runs the whole effect: drawn for both laps, half each.
	std::vector<const MeshDraw*> crystals;
	for (const MeshDraw& m : list.meshes)
		if (m.trackId == e.tracks[0].id) crystals.push_back(&m);
	REQUIRE(crystals.size() == 2);
	const Track& c = e.tracks[0];
	const float mainA = c.tint.eval(2.85f).a * c.envelope(2.85f);
	const float headA = c.tint.eval(0.15f).a * c.envelope(0.15f);
	CHECK(crystals[0]->tint.a == doctest::Approx(mainA * 0.5f).epsilon(0.02));
	CHECK(crystals[1]->tint.a == doctest::Approx(headA * 0.5f).epsilon(0.02));
	// "motes" runs the whole effect too.
	const uint32_t motes = e.tracks[3].id;
	auto moteIds = [&] {
		std::vector<uint32_t> out;
		for (const ParticleBatch& b : list.batches)
			if (b.trackId == motes)
				for (size_t i = b.first; i < b.first + b.count; ++i) out.push_back(list.particles[i].id);
		return out;
	};
	const std::vector<uint32_t> before = moteIds();
	REQUIRE(before.size() > 10);

	for (int i = 0; i < 12; ++i) {	// past the end: the next lap carries on from 0.3
		player.advance(1.f / 60.f);
		list.clear();
		player.collect(list);
	}
	CHECK_FALSE(player.crossfading());
	CHECK(player.time() > 0.3f);
	CHECK(player.time() < 0.4f);
	// No fresh start: the motes in the air are still there (but for any that
	// came to the end of their lives).
	const std::vector<uint32_t> after = moteIds();
	size_t kept = 0;
	for (uint32_t id : before) kept += std::find(after.begin(), after.end(), id) != after.end();
	CHECK(kept >= before.size() * 8 / 10);
}

TEST_CASE("a looping sound that spans a loop plays through its seam")
{
	Effect e;
	e.duration = 3.f;
	Track& t = e.addTrack(TrackType::Sound);
	t.start = 0.2f;
	t.end = 1.8f;
	auto* snd = t.as<SoundTrackData>();
	snd->file = "roar.wav";
	snd->loop = true;
	// it covers the loop from 0.5 to 1.5, or exactly 0.2 to 1.8
	CHECK(soundRunsThroughLoop(t, 0.5f, 1.5f));
	CHECK(soundRunsThroughLoop(t, 0.2f, 1.8f));
	// it starts or ends inside the loop, so each lap starts it over
	CHECK_FALSE(soundRunsThroughLoop(t, 0.1f, 1.5f));
	CHECK_FALSE(soundRunsThroughLoop(t, 0.5f, 2.f));
	CHECK_FALSE(soundRunsThroughLoop(t, 1.f, 1.f));
	// a one-shot sound replays each lap
	snd->loop = false;
	CHECK_FALSE(soundRunsThroughLoop(t, 0.5f, 1.5f));
	// only sound tracks have voices
	Track& m = e.addTrack(TrackType::Events);
	m.start = 0.f;
	m.end = 3.f;
	CHECK_FALSE(soundRunsThroughLoop(m, 0.5f, 1.5f));
}

TEST_CASE("view solo shows only its tracks and leaves the effect alone")
{
	Effect e;
	const uint32_t a = e.addTrack(TrackType::Particles, "a").id;
	const uint32_t b = e.addTrack(TrackType::Particles, "b").id;
	const std::string before = saveEffectString(e);
	EffectPlayer player;
	player.bind(&e, nullptr);
	player.setViewSolo({ a });
	player.seek(0.5f);
	RenderList list;
	player.collect(list);
	REQUIRE(list.batches.size() == 1);
	CHECK(list.batches[0].trackId == a);
	CHECK(saveEffectString(e) == before);
	player.setViewSolo({});
	list.clear();
	player.collect(list);
	CHECK(list.batches.size() == 2);
	CHECK(e.find(b)->enabled);
}

TEST_CASE("view solo overrides a saved solo and keeps a disabled track hidden")
{
	Effect e;
	const uint32_t a = e.addTrack(TrackType::Particles, "a").id;
	const uint32_t b = e.addTrack(TrackType::Particles, "b").id;
	e.find(a)->solo = true;
	EffectPlayer player;
	player.bind(&e, nullptr);
	player.setViewSolo({ b });
	CHECK(player.shown(*e.find(b)));
	CHECK_FALSE(player.shown(*e.find(a)));
	e.find(b)->enabled = false;
	CHECK_FALSE(player.shown(*e.find(b)));
}

TEST_CASE("view solo forgets deleted tracks")
{
	Effect e;
	const uint32_t a = e.addTrack(TrackType::Particles, "a").id;
	const uint32_t b = e.addTrack(TrackType::Particles, "b").id;
	EffectPlayer player;
	player.bind(&e, nullptr);
	player.setViewSolo({ a });
	e.remove(a);
	player.seek(0.5f);
	RenderList list;
	player.collect(list);
	CHECK(player.viewSolo().empty());
	REQUIRE(list.batches.size() == 1);
	CHECK(list.batches[0].trackId == b);
}

TEST_CASE("solo and unsolo leaves particles as if never soloed")
{
	Effect e;
	const uint32_t a = e.addTrack(TrackType::Particles, "a").id;
	e.addTrack(TrackType::Particles, "b");
	EffectPlayer soloed, plain;
	soloed.bind(&e, nullptr);
	plain.bind(&e, nullptr);
	RenderList one, other;
	soloed.setViewSolo({ a });
	soloed.seek(0.3f);
	soloed.collect(one);
	soloed.setViewSolo({});
	soloed.seek(0.8f);
	one.clear();
	soloed.collect(one);
	plain.seek(0.3f);
	plain.collect(other);
	plain.seek(0.8f);
	other.clear();
	plain.collect(other);
	REQUIRE(one.particles.size() == other.particles.size());
	REQUIRE(one.particles.size() > 0);
	for (size_t i = 0; i < one.particles.size(); ++i) CHECK(one.particles[i].pos == other.particles[i].pos);
}

namespace {
	// trailEffect: track length, authored height, particle life
	constexpr float kTrailLength = 5.f;
	constexpr float kAuthoredHeight = 5.f;
	constexpr float kTrailLife = 2.f;

	// One point emitter, `rate` a second, motionless particles.
	Effect trailEffect(float rate)
	{
		Effect e;
		e.duration = kTrailLength;
		e.loop = false;
		Track& t = e.addTrack(TrackType::Particles, "head");
		t.start = 0.f;
		t.end = kTrailLength;
		t.transform.position = Vec3Curve(glm::vec3(0.f, kAuthoredHeight, 0.f));	// authored: up out of the way
		EmitterParams& p = t.as<ParticleTrackData>()->emitter;
		p.shape = EmitterShape::Point;
		p.rate = FloatCurve(rate);
		p.lifeMin = p.lifeMax = FloatCurve(kTrailLife);
		p.speedMin = p.speedMax = FloatCurve(0.f);
		p.gravity = Vec3Curve(glm::vec3(0.f));
		p.drag = FloatCurve(0.f);
		p.collide = false;
		return e;
	}
	glm::mat4 at(glm::vec3 p) { return glm::translate(glm::mat4(1.f), p); }
}

TEST_CASE("a driven emitter follows the caller's path and leaves an even trail")
{
	// 0.2 units a frame: far more than a particle step
	constexpr float kRate = 600.f;
	constexpr float kSpeed = 6.f;
	constexpr float kFrameDt = 1.f / 30.f;
	constexpr int kFrames = 15;
	// an even trail is kSpeed / kRate apart; clumps leave frame-sized gaps
	constexpr float kMaxGap = 5.f * kSpeed / kRate;
	constexpr float kMinShare = 0.9f;	// of those emitted
	constexpr float kEndTolerance = 0.02f;
	constexpr float kBehindStart = -1e-3f;	// rounding below x = 0
	constexpr float kLetGo = 0.1f;	// played after undrive

	Effect e = trailEffect(kRate);
	EffectPlayer player;
	player.bind(&e, nullptr);
	CHECK_FALSE(player.drive("nope", at(glm::vec3(0.f))));
	player.play();
	float time = 0.f;
	RenderList list;
	for (int f = 0; f < kFrames; ++f) {
		if (f) player.advance(kFrameDt), time += kFrameDt;
		REQUIRE(player.drive("head", at(glm::vec3(kSpeed * time, 0.f, 0.f))));
		list.clear();
		player.collect(list);
	}
	CHECK(player.driven("head"));
	std::vector<float> xs;
	for (const ParticleVisual& v : list.particles) {
		CHECK(v.pos.y == doctest::Approx(0.f));	// never at the authored place
		xs.push_back(v.pos.x);
	}
	REQUIRE(float(xs.size()) > kMinShare * kRate * time);
	std::sort(xs.begin(), xs.end());
	CHECK(xs.front() > kBehindStart);
	CHECK(xs.back() == doctest::Approx(kSpeed * time).epsilon(kEndTolerance));
	float gap = 0.f;
	for (size_t k = 1; k < xs.size(); ++k) gap = std::max(gap, xs[k] - xs[k - 1]);
	CHECK(gap < kMaxGap);

	// undriven: new particles at the authored place
	player.undrive("head");
	CHECK_FALSE(player.driven("head"));
	player.advance(kLetGo);
	list.clear();
	player.collect(list);
	CHECK(std::any_of(list.particles.begin(), list.particles.end(),
		[](const ParticleVisual& v) { return v.pos.y == doctest::Approx(kAuthoredHeight); }));
}

TEST_CASE("a driven line emitter scaled along X spans the distance: a beam")
{
	constexpr float kRate = 2000.f;
	constexpr float kLife = 0.05f;	// only this frame's beam lives
	constexpr float kFrameDt = 1.f / 60.f;
	constexpr int kFrames = 6;
	constexpr size_t kMinParticles = 50;
	constexpr float kSideTolerance = 0.001f;
	constexpr float kEndTolerance = 0.05f;

	Effect e = trailEffect(kRate);
	auto& p = e.tracks[0].as<ParticleTrackData>()->emitter;
	p.shape = EmitterShape::Line;
	p.length = 1.f;	// X scale = beam length
	p.lifeMin = p.lifeMax = FloatCurve(kLife);
	EffectPlayer player;
	player.bind(&e, nullptr);
	player.play();
	const glm::vec3 a(1.f, 0.f, 2.f), b(1.f, 0.f, 9.f);	// along +Z
	// +X onto +Z, scaled from a to b
	const glm::mat4 beam = glm::translate(glm::mat4(1.f), (a + b) * 0.5f)
		* glm::rotate(glm::mat4(1.f), -glm::half_pi<float>(), glm::vec3(0.f, 1.f, 0.f))
		* glm::scale(glm::mat4(1.f), glm::vec3(glm::distance(a, b), 1.f, 1.f));
	RenderList list;
	for (int f = 0; f < kFrames; ++f) {
		if (f) player.advance(kFrameDt);
		player.drive("head", beam);
		list.clear();
		player.collect(list);
	}
	REQUIRE(list.particles.size() > kMinParticles);
	float lo = std::numeric_limits<float>::max(), hi = std::numeric_limits<float>::lowest();
	for (const ParticleVisual& v : list.particles) {
		CHECK(v.pos.x == doctest::Approx(a.x).epsilon(kSideTolerance));
		lo = std::min(lo, v.pos.z);
		hi = std::max(hi, v.pos.z);
	}
	CHECK(lo == doctest::Approx(a.z).epsilon(kEndTolerance));
	CHECK(hi == doctest::Approx(b.z).epsilon(kEndTolerance));
}

TEST_CASE("drive moves the named track and the tracks named after it")
{
	constexpr float kRate = 60.f;
	Effect e = trailEffect(kRate);
	e.tracks[0].name = "packet";
	e.addTrack(TrackType::Particles, "packet trail");
	e.addTrack(TrackType::Particles, "packets");	// not "packet" and a space: left alone
	EffectPlayer player;
	player.bind(&e, nullptr);
	CHECK(player.drive("packet", glm::mat4(1.f)));
	CHECK(player.driven("packet trail"));
	CHECK_FALSE(player.driven("packets"));
	player.undrive("packet");
	CHECK_FALSE(player.driven("packet trail"));
}

TEST_CASE("a drive that starts or stops mid-play leaves no streak across the jump")
{
	constexpr float kRate = 600.f;
	constexpr float kFrameDt = 1.f / 30.f;
	constexpr int kFrames = 6;
	constexpr float kAway = 10.f;	// the driven place, along X at height 0
	constexpr float kNear = 0.01f;	// how close to either place counts as at it

	Effect e = trailEffect(kRate);
	EffectPlayer player;
	player.bind(&e, nullptr);
	player.play();
	RenderList list;
	auto run = [&] {
		for (int f = 0; f < kFrames; ++f) {
			player.advance(kFrameDt);
			list.clear();
			player.collect(list);
		}
	};
	// every particle at the authored place or the driven one, none between
	auto between = [&] {
		return std::count_if(list.particles.begin(), list.particles.end(), [&](const ParticleVisual& v) {
			return v.pos.y > kNear && v.pos.y < kAuthoredHeight - kNear;
		});
	};
	run();	// authored
	player.drive("head", at(glm::vec3(kAway, 0.f, 0.f)));
	run();
	CHECK(between() == 0);
	player.undrive("head");
	run();
	CHECK(between() == 0);
}

TEST_CASE("a driven emitter in a loop leaves an even trail across the wraps")
{
	constexpr float kRate = 600.f;
	constexpr float kSpeed = 6.f;
	constexpr float kFrameDt = 1.f / 30.f;
	constexpr int kFrames = 30;	// a second: several laps
	constexpr float kLap = 0.29f;	// not a whole number of frames: wraps fall inside them
	constexpr float kMaxGap = 5.f * kSpeed / kRate;
	// An even trail puts kRate / kSpeed particles on a unit of path, each on
	// its own spot; a step emitted in one place stacks them.
	constexpr float kWindow = kMaxGap;
	constexpr float kMaxInWindow = 2.f * kWindow * kRate / kSpeed;
	constexpr float kSameSpot = 1e-4f;
	constexpr size_t kMaxOnSpot = 2;

	// a flight stage that loops until the game moves on (the effect ends
	// after it), and the effect's own loop, each with and without a crossfade
	enum class Loop { Stage, StageCrossfade, Effect, EffectCrossfade };
	for (const Loop loop : { Loop::Stage, Loop::StageCrossfade, Loop::Effect, Loop::EffectCrossfade }) {
		CAPTURE(int(loop));
		constexpr float kCrossfade = 0.1f;
		Effect e = trailEffect(kRate);
		if (loop == Loop::Effect || loop == Loop::EffectCrossfade) {
			e.loop = true;
			e.duration = e.tracks[0].end = kLap;
			e.loopCrossfade = loop == Loop::EffectCrossfade ? kCrossfade : 0.f;
		} else {
			e.loop = false;
			e.stages = { { "fly", 0.f, true, loop == Loop::StageCrossfade ? kCrossfade : 0.f }, { "hit", kLap, false } };
		}
		EffectPlayer player;
		player.bind(&e, nullptr);
		player.play();
		float time = 0.f;
		RenderList list;
		for (int f = 0; f < kFrames; ++f) {
			if (f) player.advance(kFrameDt), time += kFrameDt;
			player.drive("head", at(glm::vec3(kSpeed * time, 0.f, 0.f)));
			list.clear();
			player.collect(list);
		}
		std::vector<float> xs;
		for (const ParticleVisual& v : list.particles) xs.push_back(v.pos.x);
		REQUIRE(!xs.empty());
		std::sort(xs.begin(), xs.end());
		float gap = 0.f;
		for (size_t k = 1; k < xs.size(); ++k) gap = std::max(gap, xs[k] - xs[k - 1]);
		CHECK(gap < kMaxGap);
		size_t crowd = 0;
		for (size_t k = 0, j = 0; k < xs.size(); ++k) {
			while (xs[k] - xs[j] > kWindow) ++j;
			crowd = std::max(crowd, k - j + 1);
		}
		CHECK(float(crowd) <= kMaxInWindow);
		size_t stack = 1;
		for (size_t k = 1, run = 1; k < xs.size(); ++k) {
			run = xs[k] - xs[k - 1] < kSameSpot ? run + 1 : 1;
			stack = std::max(stack, run);
		}
		CHECK(stack <= kMaxOnSpot);
		CHECK(xs.back() == doctest::Approx(kSpeed * time).epsilon(0.02));
	}
}

TEST_CASE("a driven emitter moved while paused, across a seek or on a replay leaves no streak")
{
	constexpr float kRate = 600.f;
	constexpr float kFrameDt = 1.f / 30.f;
	constexpr int kFrames = 6;
	constexpr float kAway = 10.f;	// the second place, along X
	constexpr float kNear = 0.01f;	// how close to either place counts as at it

	enum class Move { Paused, DriveThenSeek, SeekThenDrive, Replay };
	for (const Move move : { Move::Paused, Move::DriveThenSeek, Move::SeekThenDrive, Move::Replay }) {
		CAPTURE(int(move));
		Effect e = trailEffect(kRate);
		EffectPlayer player;
		player.bind(&e, nullptr);
		player.play();
		RenderList list;
		auto collect = [&] {
			list.clear();
			player.collect(list);
		};
		auto run = [&] {
			for (int f = 0; f < kFrames; ++f) {
				player.advance(kFrameDt);
				collect();
			}
		};
		const glm::mat4 away = at(glm::vec3(kAway, 0.f, 0.f));
		player.drive("head", at(glm::vec3(0.f)));
		run();
		const float now = player.time();
		switch (move) {
		case Move::Paused:
			player.pause();
			player.drive("head", away);
			collect();
			player.play();
			break;
		case Move::DriveThenSeek:
			player.drive("head", away);
			player.seek(now);
			break;
		case Move::SeekThenDrive:
			player.seek(now);
			player.drive("head", away);
			break;
		case Move::Replay:	// the next shot from another place
			player.stop();
			player.drive("head", away);
			player.play();
			break;
		}
		run();
		// every particle at one place or the other, none between
		CHECK(std::count_if(list.particles.begin(), list.particles.end(), [&](const ParticleVisual& v) {
			return v.pos.x > kNear && v.pos.x < kAway - kNear;
		}) == 0);
	}
}

TEST_CASE("a renamed track no longer follows the name that drove it")
{
	constexpr float kRate = 600.f;
	constexpr float kFrameDt = 1.f / 30.f;
	constexpr int kFrames = 6;

	Effect e = trailEffect(kRate);
	EffectPlayer player;
	player.bind(&e, nullptr);
	player.play();
	RenderList list;
	auto run = [&] {
		for (int f = 0; f < kFrames; ++f) {
			player.advance(kFrameDt);
			list.clear();
			player.collect(list);
		}
	};
	player.drive("head", at(glm::vec3(0.f)));
	run();
	e.tracks[0].name = "smoke";
	run();
	CHECK_FALSE(player.driven("head"));
	CHECK_FALSE(player.driven("smoke"));
	// the newest particles are back at the authored place
	const auto newest = std::max_element(list.particles.begin(), list.particles.end(),
		[](const ParticleVisual& a, const ParticleVisual& b) { return a.id < b.id; });
	REQUIRE(newest != list.particles.end());
	CHECK(newest->pos.y == doctest::Approx(kAuthoredHeight));
}

TEST_CASE("a mesh clip's position is the area under its speed curve")
{
	const std::string samples = FXFORGE_SAMPLES_DIR;
	Effect e;
	std::string error;
	REQUIRE_MESSAGE(loadEffect(samples + "/effects/tentacle_summon.fxeffect", e, error), error);
	AssetCache assets;
	assets.setBaseDir(samples + "/effects");
	EffectPlayer player;
	player.bind(&e, &assets);

	const auto meshTrack = std::find_if(e.tracks.begin(), e.tracks.end(),
		[](const Track& t) { return t.type() == TrackType::Mesh; });
	REQUIRE(meshTrack != e.tracks.end());
	auto* mesh = meshTrack->as<MeshTrackData>();
	meshTrack->start = 0.f;
	mesh->clipOffset = 0.f;

	auto pose = [&](float time) {
		player.seek(time);
		RenderList list;
		player.collect(list);
		for (const MeshDraw& md : list.meshes)
			if (md.trackId == meshTrack->id)
				return std::vector<glm::mat4>(list.joints.begin() + md.nodes[0].jointOffset,
					list.joints.begin() + md.nodes[0].jointOffset + md.nodes[0].jointCount);
		return std::vector<glm::mat4>();
	};

	// A ramp from 0 to 2 over a second is 0.25 s into the clip at 0.5 s,
	// as half speed is.
	mesh->speed = FloatCurve(0.5f);
	const std::vector<glm::mat4> half = pose(0.5f);
	mesh->speed = FloatCurve(1.f);
	const std::vector<glm::mat4> full = pose(0.5f);
	mesh->speed.keys = { { 0.f, 0.f, Interp::Linear }, { 1.f, 2.f, Interp::Linear } };
	const std::vector<glm::mat4> ramped = pose(0.5f);
	REQUIRE(!half.empty());
	REQUIRE(ramped.size() == half.size());
	CHECK(ramped == half);
	CHECK(ramped != full);

	// A key time or value too big for a float, as a damaged file can have,
	// leaves the clip at its start.
	mesh->speed = FloatCurve(0.f);
	const std::vector<glm::mat4> start = pose(0.5f);
	const float inf = std::numeric_limits<float>::infinity();
	mesh->speed.keys = { { inf, 1.f, Interp::Linear } };
	CHECK(pose(0.5f) == start);
	mesh->speed.keys = { { 0.f, inf, Interp::Linear } };
	CHECK(pose(0.5f) == start);
}
