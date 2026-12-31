#include "core/edits.h"
#include "core/edits.h"
#include "core/inspect.h"
#include "core/parameters.h"
#include "core/player.h"
#include "core/serialize.h"

#include <doctest/doctest.h>

using namespace fx;

namespace {

Effect spark()
{
	Effect e;
	e.duration = 4.f;
	Track& t = e.addTrack(TrackType::Particles, "sparks");
	EmitterParams& em = std::get<ParticleTrackData>(t.data).emitter;
	em.rate = FloatCurve(60.f);
	em.lifeMin = em.lifeMax = FloatCurve(2.f);
	em.colorOverLife = ColorCurve(glm::vec4(1.f, 1.f, 1.f, 0.5f));
	t.tint.keys = { { 0.f, glm::vec4(1.f) }, { 1.f, glm::vec4(0.5f, 0.5f, 0.5f, 0.25f) } };

	Parameter power{ "power" };
	power.links.push_back({ t.id, "emitter.rate", LinkMode::Multiply, 0.f, 1.f });
	Parameter team{ "team", ParameterKind::Color };
	team.links.push_back({ t.id, "track.tint", LinkMode::Replace });
	e.parameters = { power, team };
	return e;
}

const Property* row(std::vector<Property>& props, const std::string& id) { return findProperty(props, id); }

} // namespace

TEST_CASE("parameter values go into the properties they are linked to")
{
	Effect e = spark();
	e.parameters[0].value = 0.25f;
	e.parameters[1].color = { 0.1f, 0.2f, 3.f };
	applyParameters(e);
	CHECK(e.tracks[0].as<ParticleTrackData>()->emitter.rate.constant == doctest::Approx(15.f));
	// every key of a curve, and a colour leaves the alpha alone
	CHECK(e.tracks[0].tint.keys[0].value == glm::vec4(0.1f, 0.2f, 3.f, 1.f));
	CHECK(e.tracks[0].tint.keys[1].value == glm::vec4(0.1f, 0.2f, 3.f, 0.25f));
}

TEST_CASE("a parameter's links multiply, replace, add and stay in range")
{
	Effect e = spark();
	const uint32_t id = e.tracks[0].id;
	Parameter p{ "p", ParameterKind::Number, 5.f, 0.f, 10.f };
	p.links = {
		{ id, "track.weight", LinkMode::Replace, 0.f, 4.f },
		{ id, "transform.none", LinkMode::Add, 0.f, 1.f },	// ignored
		{ id, "emitter.sizeRandom", LinkMode::Add, 0.f, 50.f },
		{ id, "emitter.burstCount", LinkMode::Add, 0.f, 9.f },
	};
	e.tracks[0].as<ParticleTrackData>()->emitter.burstCount = 2;
	e.parameters = { p };
	applyParameters(e);
	CHECK(e.tracks[0].weight.constant == doctest::Approx(2.f));
	CHECK(e.tracks[0].as<ParticleTrackData>()->emitter.sizeRandom == 1.f);
	CHECK(e.tracks[0].as<ParticleTrackData>()->emitter.burstCount == 7);
}

TEST_CASE("what a parameter may be linked to")
{
	Effect e = spark();
	auto props = trackProperties(e.tracks[0]);
	CHECK(linkable(*row(props, "emitter.rate"), ParameterKind::Number));
	CHECK(linkable(*row(props, "track.tint"), ParameterKind::Color));
	CHECK(linkable(*row(props, "track.tint"), ParameterKind::Number));
	CHECK_FALSE(linkable(*row(props, "emitter.rate"), ParameterKind::Color));
	CHECK_FALSE(linkable(*row(props, "track.start"), ParameterKind::Number));
	CHECK_FALSE(linkable(*row(props, "emitter.texture"), ParameterKind::Number));
	CHECK_FALSE(linkable(*row(props, "emitter.seed"), ParameterKind::Number));
}

TEST_CASE("the player steers particles in the air without starting them over")
{
	Effect e = spark();
	EffectPlayer player;
	player.bind(&e, nullptr);
	RenderList list;
	auto run = [&](int steps) {
		for (int i = 0; i < steps; ++i) {
			player.advance(1.f / 60.f);
			list.clear();
			player.collect(list);
		}
	};
	player.play();
	run(60);
	const size_t full = player.particleCount();
	CHECK(full > 50);
	CHECK(player.setParameter("power", 0.f));
	CHECK(player.parameter("power") == 0.f);
	run(30);
	CHECK(player.particleCount() == full);	// none added, none lost
	CHECK(player.setParameter("power", 7.f));	// kept within its range
	CHECK(player.parameter("power") == 1.f);
	run(30);
	CHECK(player.particleCount() > full + 20);

	CHECK(player.setParameter("team", glm::vec3(0.f, 1.f, 0.f)));
	run(1);
	REQUIRE_FALSE(list.batches.empty());
	CHECK(list.batches[0].tint.r == 0.f);
	CHECK(list.batches[0].tint.g > 0.f);

	CHECK_FALSE(player.setParameter("none", 1.f));
	CHECK_FALSE(player.setParameter("team", 1.f));
	CHECK_FALSE(player.setParameter("power", glm::vec3(1.f)));

	// paused: as if the value had been there from the start
	player.pause();
	player.setParameter("power", 0.f);
	list.clear();
	player.collect(list);
	CHECK(player.particleCount() == 0);
	player.clearParameters();
	list.clear();
	player.collect(list);
	CHECK(player.particleCount() > 50);
	CHECK(player.parameterColor("team") == glm::vec3(1.f));
}

TEST_CASE("edits of the effect reach a player with values set")
{
	Effect e = spark();
	EffectPlayer player;
	player.bind(&e, nullptr);
	player.setParameter("team", glm::vec3(1.f, 0.f, 0.f));
	player.seek(1.f);
	RenderList list;
	player.collect(list);
	REQUIRE_FALSE(list.batches.empty());
	CHECK(list.batches[0].tint.g == 0.f);
	e.parameters[1].links.clear();
	list.clear();
	player.collect(list);
	CHECK(list.batches[0].tint.g > 0.f);
	e.tracks[0].enabled = false;
	list.clear();
	player.collect(list);
	CHECK(list.particles.empty());
}

TEST_CASE("parameters are saved, and repaired when a file is off")
{
	Effect e = spark();
	Effect back;
	std::string error;
	REQUIRE(loadEffectString(saveEffectString(e), back, error));
	CHECK(back == e);

	const std::string text = R"({ "format": "fxforge.effect", "version": 1, "tracks": [ { "id": 1, "type": "mesh" } ],
		"parameters": [ { "name": "a", "min": 2, "max": 1, "value": 9, "links": [ { "track": 1, "property": "track.weight" },
			{ "track": 5, "property": "track.weight" } ] }, { "name": "a", "type": "color", "color": [ -1, 0.5, 99 ] }, 3 ] })";
	REQUIRE(loadEffectString(text, back, error));
	REQUIRE(back.parameters.size() == 2);
	CHECK(back.parameters[0].max == 2.f);
	CHECK(back.parameters[0].value == 2.f);
	CHECK(back.parameters[0].links.size() == 1);
	CHECK(back.parameters[1].name == "a 2");
	CHECK(back.parameters[1].color == glm::vec3(0.f, 0.5f, 16.f));
	CHECK(back.settled());
}

TEST_CASE("links follow a track that is copied or removed")
{
	Effect e = spark();
	const uint32_t id = e.tracks[0].id;
	const uint32_t copy = e.duplicate(id)->id;
	CHECK(e.parameters[0].links.size() == 2);
	CHECK(e.parameters[0].links[1].track == copy);
	e.remove(id);
	REQUIRE(e.parameters[0].links.size() == 1);
	CHECK(e.parameters[0].links[0].track == copy);
}

TEST_CASE("a property is linked to a new parameter without a change of look")
{
	Effect e;
	Track& t = e.addTrack(TrackType::Particles, "smoke");
	const uint32_t id = t.id;
	t.tint.constant = glm::vec4(0.2f, 0.4f, 0.6f, 0.5f);
	const Effect before = e;
	CHECK(linkParameter(e, -1, id, "emitter.rate") == 0);
	CHECK(linkParameter(e, -1, id, "track.tint") == 1);
	CHECK(e.parameters[0].name == "rate");
	CHECK((e.parameters[1].kind == ParameterKind::Color));
	CHECK(linkTo(e.parameters[1], id, "track.tint") != nullptr);
	CHECK(linkParameter(e, 1, id, "emitter.rate") == -1);	// a colour on a rate
	CHECK(linkParameter(e, -1, id, "track.enabled") == -1);
	Effect applied = e;
	applyParameters(applied);
	CHECK(applied.tracks == before.tracks);
	unlinkParameter(e, 1, id, "track.tint");
	CHECK(e.parameters[1].links.empty());
}

TEST_CASE("a parameter's value is read from text")
{
	Effect e = spark();
	std::string error;
	CHECK(setParameterValue(e, "power", "0.25", error));
	CHECK(e.parameters[0].value == 0.25f);
	CHECK(setParameterValue(e, "power", "7", error));
	CHECK(e.parameters[0].value == e.parameters[0].max);
	CHECK(setParameterValue(e, "team", "#ff0000", error));
	CHECK(e.parameters[1].color == glm::vec3(1.f, 0.f, 0.f));
	CHECK(setParameterValue(e, "team", "0.5,2,0", error));
	CHECK(e.parameters[1].color == glm::vec3(0.5f, 2.f, 0.f));
	for (const std::string bad : { "", "red", "1,2", "1,2,3,4", "#ff00", "nan,0,0" }) CHECK_FALSE(setParameterValue(e, "team", bad, error));
	CHECK_FALSE(setParameterValue(e, "power", "1,2,3", error));
	CHECK_FALSE(setParameterValue(e, "wind", "1", error));
	CHECK(error.find("power") != std::string::npos);
}

TEST_CASE("a list of parameters is checked against the effect")
{
	Effect e = spark();
	const std::string track = e.tracks[0].name;
	std::string error;
	auto set = [&](const nlohmann::json& list) { return edit::setParameters(e, list, error); };
	REQUIRE(set({ { { "name", "heat" }, { "min", 0 }, { "max", 10 }, { "value", 4 },
		{ "links", { { { "track", track }, { "property", "emitter.rate" }, { "from", 0.5 }, { "to", 2 } } } } },
		{ { "name", "team" }, { "color", { 1, 0, 0 } }, { "links", { { { "track", 0 }, { "property", "track.tint" } } } } } }));
	REQUIRE(e.parameters.size() == 2);
	CHECK(e.parameters[0].links[0].to == 2.f);
	CHECK((e.parameters[1].links[0].mode == LinkMode::Replace));
	const Effect kept = e;
	CHECK_FALSE(set({ { { "name", "a" } }, { { "name", "a" } } }));
	CHECK_FALSE(set({ { { "name", "a" }, { "links", { { { "track", track }, { "property", "track.nope" } } } } } }));
	CHECK_FALSE(set({ { { "name", "a" }, { "links", { { { "track", "nobody" }, { "property", "emitter.rate" } } } } } }));
	CHECK_FALSE(set({ { { "name", "a" }, { "min", 2 }, { "max", 1 } } }));
	CHECK_FALSE(set({ { "parameters", 3 } }));
	CHECK(e == kept);

	const auto shown = inspect::describeEffect(e)["parameters"];
	CHECK(shown[0]["links"][0]["track"].get<std::string>() == track);
	CHECK(shown[1]["type"].get<std::string>() == "color");
	Effect other = e;
	other.parameters.pop_back();
	const nlohmann::json diff = inspect::difference(e, other);
	CHECK(diff["parameters"]["b"].size() == 1);
	CHECK_FALSE(diff.contains("effect"));
}

TEST_CASE("text names a parameter by its number or its name, and nothing else")
{
	Effect e;
	for (const char* name : { "power", "team", "2nd" }) {
		Parameter p;
		p.name = name;
		e.parameters.push_back(p);
	}
	CHECK(findParameter(e, "team") == 1);
	CHECK(findParameter(e, "1") == 1);
	CHECK(findParameter(e, "2nd") == 2);
	for (const char* none : { "", "tea", "nobody", "-1", "3", "1 " }) CHECK(findParameter(e, none) == -1);
}
