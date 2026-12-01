#include <doctest/doctest.h>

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
