#include <doctest/doctest.h>

#include "core/effect.h"
#include "core/properties.h"
#include "core/serialize.h"

#include <nlohmann/json.hpp>

using namespace fx;

namespace {
	Effect sampleEffect()
	{
		Effect e;
		e.name = "test";
		e.duration = 2.5f;
		e.loop = false;
		for (int t = 0; t <= int(TrackType::Events); ++t) e.addTrack(TrackType(t));
		Track& p = e.tracks[0];
		p.weight.keys = { { 0.f, 0.f, Interp::Smooth }, { 0.5f, 1.f, Interp::Linear } };
		p.transform.position.setKey(1.f, glm::vec3(1.f, 2.f, 3.f));
		p.as<ParticleTrackData>()->emitter.shape = EmitterShape::Ring;
		p.as<ParticleTrackData>()->emitter.gravity = glm::vec3(0.f, -9.f, 1.f);
		e.tracks[2].as<MeshTrackData>()->clipB = "run";
		e.tracks[2].as<MeshTrackData>()->clipBlend.setKey(0.3f, 0.7f, Interp::Step);
		e.tracks[3].as<SoundTrackData>()->file = "boom.wav";
		e.tracks[4].as<EventTrackData>()->events.push_back({ 1.25f, "hit", "dmg=3" });
		e.tracks[1].blend = BlendMode::Multiply;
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
	CHECK(t.as<ParticleTrackData>()->emitter.rate == 99.f);
	setComponent(*rate, 0.f, 0, -5.f);	// clamped
	CHECK(t.as<ParticleTrackData>()->emitter.rate == 0.f);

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
