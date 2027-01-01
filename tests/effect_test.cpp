#include <doctest/doctest.h>

#include "core/effect.h"
#include "core/properties.h"
#include "core/inspect.h"
#include "core/serialize.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <string>

using namespace fx;

namespace {
	Effect sampleEffect()
	{
		Effect e;
		e.name = "test";
		e.duration = 2.5f;
		e.loop = false;
		for (int t = 0; t <= int(TrackType::Collider); ++t) e.addTrack(TrackType(t));
		Track& p = e.tracks[0];
		p.weight.keys = { { 0.f, 0.f, Interp::Smooth }, { 0.5f, 1.f, Interp::Linear } };
		p.transform.position.setKey(1.f, glm::vec3(1.f, 2.f, 3.f));
		p.as<ParticleTrackData>()->emitter.shape = EmitterShape::Ring;
		p.as<ParticleTrackData>()->emitter.gravity.constant = glm::vec3(0.f, -9.f, 1.f);
		e.tracks[2].as<MeshTrackData>()->clipB = "run";
		e.tracks[2].as<MeshTrackData>()->clipBlend.setKey(0.3f, 0.7f, Interp::Step);
		e.tracks[2].as<MeshTrackData>()->speed.setKey(0.2f, 0.5f, Interp::Smooth);
		e.tracks[2].as<MeshTrackData>()->glass = 0.6f;
		e.tracks[2].as<MeshTrackData>()->frost = 0.25f;
		e.tracks[3].as<SoundTrackData>()->file = "boom.wav";
		e.tracks[4].as<EventTrackData>()->events.push_back({ 1.25f, "hit", "dmg=3" });
		e.tracks[1].blend = BlendMode::Multiply;
		EmitterParams& em = p.as<ParticleTrackData>()->emitter;
		em.radius.keys = { { 0.f, 0.5f, Interp::Smooth }, { 1.f, 2.f } };
		em.direction = EmitDirection::Inward;
		em.orient = ParticleOrient::Vertical;
		em.shading = ParticleShading::Rim;
		em.flipMode = FlipbookMode::Loop;
		em.mesh = "shard.glb";
		em.erosionOverLife.keys = { { 0.f, 0.f }, { 1.f, 1.f } };
		e.tracks[0].blend = BlendMode::Cutout;
		ForceTrackData& f = *e.tracks[5].as<ForceTrackData>();
		f.kind = ForceKind::Vortex;
		f.falloff = ForceFalloff::InverseSquare;
		f.strength.keys = { { 0.f, 1.f }, { 2.f, -3.f } };
		f.absorbRadius = 0.25f;
		ColliderTrackData& c = *e.tracks[6].as<ColliderTrackData>();
		c.shape = ColliderShape::Box;
		c.size = glm::vec3(1.f, 2.f, 3.f);
		c.inside = true;
		c.lifeLoss = 0.5f;
		return e;
	}
}

TEST_CASE("tracks: add, duplicate, remove, solo")
{
	Effect e;
	Track& a = e.addTrack(TrackType::Particles);
	const uint32_t aId = a.id;
	Track& b = e.addTrack(TrackType::Mesh, "hero");
	CHECK(b.name == "hero");
	CHECK((b.blend == BlendMode::Alpha));
	Track* c = e.duplicate(aId);
	REQUIRE(c);
	CHECK(c->id != aId);
	CHECK(e.indexOf(c->id) == 1);
	CHECK(e.audible(e.tracks[0]));
	e.tracks[2].solo = true;
	CHECK_FALSE(e.audible(e.tracks[0]));
	CHECK(e.audible(e.tracks[2]));
	CHECK(e.remove(aId));
	CHECK(e.tracks.size() == 2);
	CHECK_FALSE(e.remove(aId));
}

TEST_CASE("envelope: weight and fades")
{
	Track t;
	t.start = 1.f;
	t.end = 3.f;
	t.fadeIn = 0.5f;
	t.fadeOut = 1.f;
	CHECK(t.envelope(0.f) == doctest::Approx(0.f));
	CHECK(t.envelope(0.25f) == doctest::Approx(0.5f));
	CHECK(t.envelope(0.75f) == doctest::Approx(1.f));
	CHECK(t.envelope(1.5f) == doctest::Approx(0.5f));
	t.weight = FloatCurve(0.5f);
	CHECK(t.envelope(0.75f) == doctest::Approx(0.5f));
}

TEST_CASE("effects survive a JSON round trip")
{
	const Effect e = sampleEffect();
	const std::string text = saveEffectString(e);
	Effect back;
	std::string error;
	REQUIRE(loadEffectString(text, back, error));
	CHECK(back == e);
	CHECK(saveEffectString(back) == text);
}

TEST_CASE("stages that start together are pulled apart")
{
	Effect e;
	e.duration = 3.f;
	e.stages = { { "a", 1.f }, { "b", 2.f }, { "c", 2.5f }, { "d", 2.f } };
	CHECK_FALSE(e.stagesSettled());
	int follow = 3;	// "d"
	e.sortStages(&follow);
	REQUIRE(e.stages.size() == 4);
	CHECK(e.stages[1].name == "b");
	CHECK(e.stages[2].name == "d");
	CHECK(follow == 2);
	CHECK(e.stages[2].start == doctest::Approx(2.f + kMinStageLength));
	CHECK(e.stagesSettled());
	for (int i = 0; i < 4; ++i) CHECK(e.stageAt(e.stages[size_t(i)].start) == i);

	// A shorter effect piles the late stages at its end: each keeps a step.
	e.duration = 1.5f;
	CHECK_FALSE(e.stagesSettled());
	e.sortStages();
	CHECK(e.stagesSettled());
	CHECK(e.stages.back().start <= 1.5f - kMinStageLength + 1e-5f);
	for (int i = 0; i < 4; ++i) {
		CHECK(e.stageAt(e.stages[size_t(i)].start) == i);
		CHECK(e.stageEnd(i) - e.stages[size_t(i)].start >= kMinStageLength - 1e-4f);
	}
	// Sorting again changes nothing.
	const std::vector<Stage> once = e.stages;
	e.sortStages();
	CHECK(e.stages == once);

	// A stage added where one starts still gets its own index.
	Effect f;
	f.duration = 2.f;
	f.addStage(1.f, "x");
	const int y = f.addStage(1.f, "y");
	CHECK(f.stages[size_t(y)].name == "y");
	CHECK(f.stages[0].start != f.stages[1].start);
}

TEST_CASE("glow is written only when set and loads within its limits")
{
	Effect e = sampleEffect();
	CHECK_FALSE(e.glow.on());
	CHECK(saveEffectString(e).find("\"glow\"") == std::string::npos);

	e.glow = { 1.5f, 0.6f, 0.25f };
	CHECK(e.glow.on());
	Effect back;
	std::string error;
	REQUIRE(loadEffectString(saveEffectString(e), back, error));
	CHECK(back.glow == e.glow);
	CHECK(back == e);

	REQUIRE(loadEffectString(R"({"format":"fxforge.effect","version":1,"duration":2,
		"glow":{"strength":-4,"threshold":1e9,"radius":7}})", back, error));
	CHECK(back.glow.strength == 0.f);
	CHECK(back.glow.threshold == kMaxGlowThreshold);
	CHECK(back.glow.radius == 1.f);
}

TEST_CASE("stages survive a round trip and load in order")
{
	Effect e = sampleEffect();
	CHECK(e.addStage(1.f, "hold") == 0);
	CHECK(e.addStage(0.f) == 0);	// goes first
	e.stages[1].loop = true;
	e.stages[1].crossfade = 0.25f;
	e.loopCrossfade = 0.4f;
	REQUIRE(e.stages.size() == 2);
	CHECK(e.stages[0].name == "stage 2");
	const std::string text = saveEffectString(e);
	CHECK(text.find("\"crossfade\"") != std::string::npos);
	CHECK(text.find("\"loopCrossfade\"") != std::string::npos);
	Effect back;
	std::string error;
	REQUIRE(loadEffectString(text, back, error));
	CHECK(back == e);
	CHECK(back.stages[1].crossfade == 0.25f);
	CHECK(back.loopCrossfade == 0.4f);

	// Files list them in any order, and out of range.
	const char* unordered = R"({"format":"fxforge.effect","version":1,"duration":2,
		"stages":[{"name":"b","start":1.5,"loop":true},{"name":"a","start":-3},{"name":"c","start":99}]})";
	REQUIRE(loadEffectString(unordered, back, error));
	REQUIRE(back.stages.size() == 3);
	CHECK(back.stages[0].name == "a");
	CHECK(back.stages[0].start == 0.f);
	CHECK(back.stages[1].loop);
	CHECK(back.stages[2].start == doctest::Approx(2.f - kMinStageLength));	// a step before the end
	// Effects without stages write none, and no crossfades they do not have.
	CHECK(saveEffectString(sampleEffect()).find("stages") == std::string::npos);
	CHECK(saveEffectString(sampleEffect()).find("rossfade") == std::string::npos);
	const char* negative = R"({"format":"fxforge.effect","version":1,"duration":2,"loopCrossfade":-1,
		"stages":[{"name":"b","start":1,"loop":true,"crossfade":-2}]})";
	REQUIRE(loadEffectString(negative, back, error));
	CHECK(back.loopCrossfade == 0.f);
	CHECK(back.stages[0].crossfade == 0.f);
}

TEST_CASE("loading rejects other files and repairs ids")
{
	Effect e;
	std::string error;
	CHECK_FALSE(loadEffectString("{}", e, error));
	CHECK_FALSE(loadEffectString("not json", e, error));
	const char* text = R"({"format":"fxforge.effect","version":1,
		"tracks":[{"id":3,"type":"particles"},{"id":3,"type":"events"},{"type":"teapot"}]})";
	REQUIRE(loadEffectString(text, e, error));
	REQUIRE(e.tracks.size() == 2);
	CHECK(e.tracks[0].id != e.tracks[1].id);
	CHECK(e.nextId > std::max(e.tracks[0].id, e.tracks[1].id));
	// a missing field keeps its default
	CHECK(e.tracks[0].as<ParticleTrackData>()->emitter.rate == EmitterParams().rate);
}

TEST_CASE("properties edit values and key animated curves")
{
	Effect e = sampleEffect();
	Track& t = e.tracks[0];
	auto props = trackProperties(t);
	const Property* rate = findProperty(props, "emitter.rate");
	REQUIRE(rate);
	setComponent(*rate, 0.f, 0, 99.f);
	CHECK(t.as<ParticleTrackData>()->emitter.rate.constant == 99.f);
	setComponent(*rate, 0.f, 0, -5.f);	// clamped
	CHECK(t.as<ParticleTrackData>()->emitter.rate.constant == 0.f);

	const Property* pos = findProperty(props, "track.position");
	REQUIRE(pos);
	CHECK(curveAnimated(*pos));
	setComponent(*pos, 2.f, 1, 7.f);	// animated: adds a key at t=2
	CHECK(keyCount(*pos) == 2);
	CHECK(getValue(*pos, 2.f).y == doctest::Approx(7.f));

	const Property* drag = findProperty(props, "emitter.rateScale");
	REQUIRE(drag);
	CHECK_FALSE(curveAnimated(*drag));
	setComponent(*drag, 0.5f, 0, 2.f);	// constant
	CHECK(keyCount(*drag) == 0);
	CHECK(addKey(*drag, 0.5f) == 0);
	CHECK(keyCount(*drag) == 1);
	CHECK(moveKey(*drag, 0, 0.75f, 0, 3.f) == 0);
	CHECK(keyTime(*drag, 0) == doctest::Approx(0.75f));
	removeKey(*drag, 0);
	CHECK(getValue(*drag, 0.f).x == doctest::Approx(3.f));

	const Property* shape = findProperty(props, "emitter.shape");
	REQUIRE(shape);
	CHECK(getText(*shape) == "ring");
	setText(*shape, "box");
	CHECK((t.as<ParticleTrackData>()->emitter.shape == EmitterShape::Box));
}

TEST_CASE("loading clamps values that size work to the inspector's ranges")
{
	Effect e;
	std::string error;
	const char* text = R"({"format":"fxforge.effect","version":1,"duration":1e30,
		"tracks":[{"type":"particles","start":-5,"end":1e9,
			"data":{"emitter":{"rate":1e30,"burstCount":2000000000,"maxParticles":-4}}},
		{"type":"baked","data":{"fps":1e9,"cache":"../../escape.fxbake"}}]})";
	REQUIRE(loadEffectString(text, e, error));
	REQUIRE(e.tracks.size() == 2);
	CHECK(e.duration == 600.f);
	CHECK(e.tracks[0].start == 0.f);
	CHECK(e.tracks[0].end == 600.f);
	const EmitterParams& em = e.tracks[0].as<ParticleTrackData>()->emitter;
	CHECK(em.rate.constant == 10000.f);
	CHECK(em.burstCount == 100000);
	CHECK(em.maxParticles == 0);
	CHECK(e.tracks[1].as<BakedParticleTrackData>()->fps == 240.f);
}

TEST_CASE("every enum value has a name that reads back")
{
	auto roundTrips = [](auto last) {
		using E = decltype(last);
		for (int i = 0; i <= int(last); ++i) {
			const std::string name = toString(E(i));
			CHECK_FALSE(name.empty());
			E back = E(i == 0 ? 1 : 0);
			CHECK(parse(name, back));
			CHECK(int(back) == i);
		}
	};
	roundTrips(BlendMode::Cutout);
	roundTrips(TrackType::Collider);
	roundTrips(EmitterShape::Mesh);
	roundTrips(EmitDirection::Random);
	roundTrips(ParticleOrient::Vertical);
	roundTrips(ParticleShading::Rim);
	roundTrips(FlipbookMode::Loop);
	roundTrips(ForceKind::Wind);
	roundTrips(ForceFalloff::InverseSquare);
	roundTrips(ColliderShape::Box);
}

TEST_CASE("files from before sprites had an orientation keep their look")
{
	Effect e;
	std::string error;
	const char* text = R"({"format":"fxforge.effect","version":1,"tracks":[
		{"type":"particles","data":{"emitter":{"stretch":0.4}}},
		{"type":"particles","data":{"emitter":{"stretch":0}}},
		{"type":"particles","data":{"emitter":{"stretch":0.4,"orient":"camera"}}},
		{"type":"baked","data":{"stretch":0.3,"source":{"stretch":0}}}]})";
	REQUIRE_MESSAGE(loadEffectString(text, e, error), error);
	REQUIRE(e.tracks.size() == 4);
	CHECK((e.tracks[0].as<ParticleTrackData>()->emitter.orient == ParticleOrient::Velocity));
	CHECK((e.tracks[1].as<ParticleTrackData>()->emitter.orient == ParticleOrient::Camera));
	CHECK((e.tracks[2].as<ParticleTrackData>()->emitter.orient == ParticleOrient::Camera));
	// a baked track's own stretch said how its sprites faced
	CHECK((e.tracks[3].as<BakedParticleTrackData>()->source.orient == ParticleOrient::Velocity));
}

TEST_CASE("the properties listed follow the emitter's and the collider's shape")
{
	Effect e = sampleEffect();
	Track& t = e.tracks[0];
	auto has = [&](Track& track, const char* id) {
		const auto props = trackProperties(track);
		return findProperty(props, id) != nullptr;
	};
	auto setShape = [&](Track& track, const char* id, const char* shape) {
		const auto props = trackProperties(track);
		const Property* p = findProperty(props, id);
		REQUIRE(p);
		setText(*p, shape);
	};
	CHECK(has(t, "emitter.radius"));	// a ring
	CHECK_FALSE(has(t, "emitter.boxSize"));
	setShape(t, "emitter.shape", "box");
	CHECK(has(t, "emitter.boxSize"));
	CHECK_FALSE(has(t, "emitter.radius"));
	setShape(t, "emitter.shape", "torus");
	CHECK(has(t, "emitter.tubeRadius"));
	CHECK(has(t, "emitter.arc"));
	setShape(t, "emitter.shape", "line");
	CHECK(has(t, "emitter.length"));
	CHECK_FALSE(has(t, "emitter.arc"));
	setShape(t, "emitter.shape", "mesh");
	CHECK(has(t, "emitter.shapeMesh"));
	CHECK((t.as<ParticleTrackData>()->emitter.shape == EmitterShape::Mesh));

	// Forces and colliders draw nothing: no tint, no blend mode.
	Track& force = e.tracks[5];
	CHECK(has(force, "force.strength"));
	CHECK(has(force, "track.position"));
	CHECK_FALSE(has(force, "track.blend"));
	Track& collider = e.tracks[6];
	CHECK(has(collider, "collider.size"));	// a box
	CHECK_FALSE(has(collider, "collider.radius"));
	setShape(collider, "collider.shape", "sphere");
	CHECK(has(collider, "collider.radius"));
	CHECK_FALSE(has(collider, "collider.size"));
	setShape(collider, "collider.shape", "plane");
	CHECK_FALSE(has(collider, "collider.radius"));
	CHECK(has(collider, "collider.bounce"));
}

TEST_CASE("groups survive a save and drop removed tracks")
{
	Effect e;
	const uint32_t a = e.addTrack(TrackType::Particles, "a").id;
	const uint32_t b = e.addTrack(TrackType::Mesh, "b").id;
	std::string error;
	REQUIRE(e.setGroup("Smoke", { a, b, a }, error));
	CHECK_FALSE(e.setGroup("Bad", { a, 999 }, error));
	CHECK(error.find("999") != std::string::npos);
	CHECK(e.groups.size() == 1);

	Effect back;
	REQUIRE(loadEffectString(saveEffectString(e), back, error));
	REQUIRE(back.findGroup("Smoke"));
	CHECK(back.findGroup("Smoke")->tracks == std::vector<uint32_t>{ a, b });
	back.remove(a);
	CHECK(back.findGroup("Smoke")->tracks == std::vector<uint32_t>{ b });
	back.remove(b);
	CHECK(back.groups.empty());
}

TEST_CASE("an effect without groups is written as before")
{
	Effect e;
	CHECK(saveEffectString(e).find("\"groups\"") == std::string::npos);
}

TEST_CASE("two groups never share a name")
{
	Effect e;
	const uint32_t a = e.addTrack(TrackType::Particles, "a").id;
	std::string error;
	REQUIRE(e.setGroup("Smoke", { a }, error));
	REQUIRE(e.setGroup("Fire", { a }, error));
	REQUIRE(inspect::setProperty(e, nullptr, "group1.name", "Smoke", error));
	CHECK_FALSE(e.settled());
	e.settle();
	CHECK(e.settled());
	CHECK(e.groups[1].name == "Smoke 2");
}

TEST_CASE("thousands of groups under one name load in good time")
{
	// A file made to be slow: naming them apart must stay near linear.
	Effect e;
	const uint32_t a = e.addTrack(TrackType::Particles, "a").id;
	for (int i = 0; i < 4000; ++i) e.groups.push_back({ "x", { a } });
	e.groups.push_back({ "x 2", { a } });
	const auto from = std::chrono::steady_clock::now();
	e.settle();
	CHECK(e.settled());
	CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count() < 1.0);
	CHECK(e.groups[1].name == "x 2");
	CHECK(e.groups[3999].name == "x 4000");
	CHECK(e.groups.back().name == "x 2 2");
}
