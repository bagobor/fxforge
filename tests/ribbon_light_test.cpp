#include <doctest/doctest.h>

#include "core/inspect.h"
#include "core/player.h"
#include "core/properties.h"
#include "core/serialize.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <limits>

using namespace fx;

namespace {

struct Played {
	AssetCache assets;
	Effect effect;
	EffectPlayer player;
	RenderList list;

	void collect(const glm::mat4& world = glm::mat4(1.f))
	{
		list.clear();
		player.collect(list, world);
	}
	const ParticleBatch* ribbon() const
	{
		for (const ParticleBatch& b : list.batches)
			if (b.ribbon) return &b;
		return nullptr;
	}
	const ParticleVisual& at(const ParticleBatch& b, size_t i) const { return list.particles[b.first + i]; }
};

/// A track that runs along X at a metre a second.
Track& runner(Effect& e, float seconds)
{
	Track& t = e.addTrack(TrackType::Ribbon, "runner");
	t.start = 0.f;
	t.end = seconds;
	t.transform.position.keys = { { 0.f, glm::vec3(0.f), Interp::Linear }, { seconds, glm::vec3(seconds, 0.f, 0.f), Interp::Linear } };
	return t;
}

} // namespace

TEST_CASE("ribbon and light tracks survive a save and load")
{
	Effect e;
	RibbonTrackData& r = *e.addTrack(TrackType::Ribbon, "band").as<RibbonTrackData>();
	r.source = "sparks";
	r.texture = "strands";
	r.trail = 0.8f;
	r.width = 0.4f;
	r.widthOverTrail.keys = { { 0.f, 1.f, Interp::Linear }, { 1.f, 0.f, Interp::Linear } };
	r.erosionOverTrail = FloatCurve(0.3f);
	r.softEdge = 0.2f;
	r.facing = RibbonFacing::Blade;
	r.mapping = RibbonMapping::Metres;
	r.tiling = 3.f;
	r.scroll = FloatCurve(-1.5f);
	r.particleColor = r.particleSize = true;
	LightTrackData& l = *e.addTrack(TrackType::Light, "lamp").as<LightTrackData>();
	l.kind = LightKind::Spot;
	l.intensity.keys = { { 0.f, 0.f, Interp::Linear }, { 1.f, 7.f, Interp::Linear } };
	l.range = FloatCurve(12.f);
	l.cone = 50.f;
	l.softness = 0.1f;
	l.flicker = 0.5f;
	l.flickerSpeed = 20.f;

	Effect back;
	std::string error;
	REQUIRE_MESSAGE(fromJson(toJson(e), back, error), error);
	REQUIRE(back.tracks.size() == 2);
	CHECK(back.tracks[0] == e.tracks[0]);
	CHECK(back.tracks[1] == e.tracks[1]);
}

TEST_CASE("damaged ribbons and lights are read with values a renderer can use")
{
	Effect e;
	e.addTrack(TrackType::Ribbon);
	e.addTrack(TrackType::Light);
	nlohmann::json j = toJson(e);
	nlohmann::json& r = j["tracks"][0]["data"];
	r["trail"] = -4.0;
	r["width"] = -1.0;
	r["facing"] = "sideways";
	nlohmann::json& l = j["tracks"][1]["data"];
	l["cone"] = 400.0;
	l["softness"] = -2.0;
	l["flicker"] = 9.0;
	Effect back;
	std::string error;
	REQUIRE_MESSAGE(fromJson(j, back, error), error);
	const RibbonTrackData& rib = *back.tracks[0].as<RibbonTrackData>();
	CHECK(rib.trail >= kMinTrail);
	CHECK(rib.width >= 0.f);
	CHECK((rib.facing == RibbonFacing::Camera));
	const LightTrackData& lamp = *back.tracks[1].as<LightTrackData>();
	CHECK(lamp.cone < 90.f);
	CHECK(lamp.softness >= 0.f);
	CHECK(lamp.flicker <= 1.f);
}

TEST_CASE("a ribbon lies along the way its track came")
{
	Played p;
	RibbonTrackData& r = *runner(p.effect, 2.f).as<RibbonTrackData>();
	r.trail = 0.5f;
	r.width = 0.3f;
	r.widthOverTrail = FloatCurve(1.f);
	p.player.bind(&p.effect, &p.assets);
	p.player.seek(1.f);
	p.collect();
	const ParticleBatch* b = p.ribbon();
	REQUIRE(b);
	REQUIRE(b->count >= 3);
	CHECK(p.at(*b, 0).pos.x == doctest::Approx(1.f));
	CHECK(p.at(*b, b->count - 1).pos.x == doctest::Approx(0.5f));
	for (size_t i = 0; i < b->count; ++i) {
		const ParticleVisual& v = p.at(*b, i);
		CHECK(v.size == doctest::Approx(0.3f));
		CHECK(v.vel.x == doctest::Approx(1.f));	// towards the head
		CHECK(v.frame == (i + 1 == b->count ? 1.f : 0.f));
		if (i) CHECK(v.pos.x < p.at(*b, i - 1).pos.x);
	}
	// it starts with its track: nothing before
	p.player.seek(0.2f);
	p.collect();
	b = p.ribbon();
	REQUIRE(b);
	CHECK(p.at(*b, b->count - 1).pos.x == doctest::Approx(0.f));
}

TEST_CASE("a ribbon is the same whether playback or a jump got there")
{
	Played a, b;
	for (Played* p : { &a, &b }) {
		runner(p->effect, 2.f);
		p->player.bind(&p->effect, &p->assets);
		p->player.seek(0.f);
	}
	a.player.play();
	for (int i = 0; i < 60; ++i) {
		a.player.advance(1.f / 60.f);
		a.collect();
	}
	b.player.seek(a.player.time());
	b.collect();
	REQUIRE(a.ribbon());
	REQUIRE(b.ribbon());
	REQUIRE(a.ribbon()->count == b.ribbon()->count);
	for (size_t i = 0; i < a.ribbon()->count; ++i)
		CHECK(glm::distance(a.at(*a.ribbon(), i).pos, b.at(*b.ribbon(), i).pos) < 1e-3f);
}

TEST_CASE("a blade ribbon lies across its track's X axis")
{
	Played p;
	Track& t = runner(p.effect, 2.f);
	t.transform.rotation = Vec3Curve(glm::vec3(0.f, 90.f, 0.f));
	t.transform.scale = Vec3Curve(glm::vec3(2.f, 1.f, 1.f));
	t.as<RibbonTrackData>()->facing = RibbonFacing::Blade;
	t.as<RibbonTrackData>()->width = 0.5f;
	p.player.bind(&p.effect, &p.assets);
	p.player.seek(1.f);
	p.collect();
	const ParticleBatch* b = p.ribbon();
	REQUIRE(b);
	CHECK(b->blade);
	CHECK(std::abs(p.at(*b, 0).vel.z) == doctest::Approx(1.f));
	CHECK(p.at(*b, 0).size == doctest::Approx(1.f));	// the scale widens it
}

TEST_CASE("every particle of a source leaves a ribbon that ends in one last point")
{
	Played p;
	Track& s = p.effect.addTrack(TrackType::Particles, "sparks");
	s.start = 0.f;
	s.end = 2.f;
	EmitterParams& em = s.as<ParticleTrackData>()->emitter;
	em.rate = FloatCurve(0.f);
	em.burstCount = 12;
	em.lifeMin = em.lifeMax = FloatCurve(1.5f);
	em.speedMin = em.speedMax = FloatCurve(2.f);
	Track& t = p.effect.addTrack(TrackType::Ribbon, "trails");
	t.start = 0.f;
	t.end = 2.f;
	t.as<RibbonTrackData>()->source = "sparks";
	t.as<RibbonTrackData>()->trail = 0.3f;
	p.player.bind(&p.effect, &p.assets);
	p.player.seek(1.f);
	p.collect();
	const ParticleBatch* b = p.ribbon();
	REQUIRE(b);
	int ends = 0;
	for (size_t i = 0; i < b->count; ++i) ends += p.at(*b, i).frame > 0.5f;
	CHECK(ends == 12);
	CHECK(p.at(*b, b->count - 1).frame == 1.f);
	CHECK(p.player.problems().empty());

	// a name that no track has is said, and draws nothing
	p.effect.tracks[1].as<RibbonTrackData>()->source = "nobody";
	p.collect();
	CHECK_FALSE(p.ribbon());
	CHECK(p.player.problems().count(p.effect.tracks[1].id) == 1);
}

TEST_CASE("a light carries its place, colour and brightness")
{
	Played p;
	Track& t = p.effect.addTrack(TrackType::Light, "lamp");
	t.start = 0.f;
	t.end = 2.f;
	t.fadeIn = 1.f;
	t.tint = ColorCurve(glm::vec4(1.f, 0.5f, 0.f, 1.f));
	t.transform.position = Vec3Curve(glm::vec3(1.f, 2.f, 3.f));
	LightTrackData& l = *t.as<LightTrackData>();
	l.intensity = FloatCurve(4.f);
	l.range = FloatCurve(3.f);
	p.player.bind(&p.effect, &p.assets);
	p.player.seek(1.5f);
	p.collect(glm::scale(glm::mat4(1.f), glm::vec3(2.f)));
	REQUIRE(p.list.lights.size() == 1);
	const LightDraw full = p.list.lights[0];
	CHECK(glm::distance(full.pos, glm::vec3(2.f, 4.f, 6.f)) < 1e-4f);
	CHECK(full.range == doctest::Approx(6.f));
	CHECK(full.color.r == doctest::Approx(4.f));
	CHECK(full.color.g == doctest::Approx(2.f));
	CHECK_FALSE(full.spot);

	p.player.seek(0.5f);
	p.collect(glm::scale(glm::mat4(1.f), glm::vec3(2.f)));
	REQUIRE(p.list.lights.size() == 1);
	CHECK(p.list.lights[0].color.r < full.color.r);

	// a spot shines along the track's -Y
	l.kind = LightKind::Spot;
	t.transform.rotation = Vec3Curve(glm::vec3(0.f, 0.f, 90.f));
	p.player.seek(1.5f);
	p.collect();
	REQUIRE(p.list.lights.size() == 1);
	CHECK(p.list.lights[0].spot);
	CHECK(p.list.lights[0].dir.x == doctest::Approx(1.f));
	CHECK(p.list.lights[0].cosInner > p.list.lights[0].cosOuter);

	const LightBlock block = lightBlock(p.list.lights);
	CHECK(block.count.x == 1.f);
	CHECK(block.lights[0][1].w > block.lights[0][2].w);
}

namespace {

/// What fx.slang's lightAt makes of light 0 at a place in the world.
glm::vec3 lightAt(const LightBlock& b, const glm::vec3& world)
{
	const glm::vec4 at = b.lights[0][0], color = b.lights[0][1], dir = b.lights[0][2];
	const glm::vec3 to = glm::vec3(at) - world;
	const float d = glm::length(to), x = std::min(d / at.w, 1.f), window = 1.f - x * x * x * x;
	const float metre2 = glm::dot(glm::vec3(dir), glm::vec3(dir));
	const float cone = glm::smoothstep(dir.w, color.w, -glm::dot(to / d, glm::vec3(dir)) / std::sqrt(metre2));
	return glm::vec3(color) * (window * window * cone * metre2 / (metre2 + d * d));
}

} // namespace

TEST_CASE("an effect drawn at any size is lit alike")
{
	Played p;
	Track& t = p.effect.addTrack(TrackType::Light, "lamp");
	t.start = 0.f;
	t.end = 2.f;
	t.transform.position = Vec3Curve(glm::vec3(0.f, 1.f, 0.f));
	LightTrackData& l = *t.as<LightTrackData>();
	l.intensity = FloatCurve(4.f);
	l.range = FloatCurve(10.f);
	p.player.bind(&p.effect, &p.assets);
	for (LightKind kind : { LightKind::Point, LightKind::Spot }) {
		l.kind = kind;
		p.player.seek(1.f);
		p.collect();
		REQUIRE(p.list.lights.size() == 1);
		const glm::vec3 floor(0.2f, 0.f, 0.f);
		const float whole = lightAt(lightBlock(p.list.lights), floor).x;
		CHECK(whole > 1.f);
		for (float scale : { 0.1f, 10.f }) {
			p.collect(glm::scale(glm::mat4(1.f), glm::vec3(scale)));
			REQUIRE(p.list.lights.size() == 1);
			CHECK(lightAt(lightBlock(p.list.lights), floor * scale).x == doctest::Approx(whole).epsilon(0.001));
		}
	}
}

TEST_CASE("a light's range takes its track's scale, as its gizmo does")
{
	Played p;
	Track& t = p.effect.addTrack(TrackType::Light, "lamp");
	t.start = 0.f;
	t.end = 2.f;
	t.transform.scale = Vec3Curve(glm::vec3(2.f));
	t.as<LightTrackData>()->range = FloatCurve(3.f);
	p.player.bind(&p.effect, &p.assets);
	p.player.seek(1.f);
	p.collect();
	REQUIRE(p.list.lights.size() == 1);
	CHECK(p.list.lights[0].range == doctest::Approx(6.f));
}

TEST_CASE("a hard spot still has an edge that rises")
{
	Played p;
	Track& t = p.effect.addTrack(TrackType::Light, "lamp");
	t.start = 0.f;
	t.end = 2.f;
	LightTrackData& l = *t.as<LightTrackData>();
	l.kind = LightKind::Spot;
	l.softness = 0.f;
	p.player.bind(&p.effect, &p.assets);
	for (float cone : { 1.f, 30.f, 89.f }) {
		l.cone = cone;
		p.player.seek(1.f);
		p.collect();
		REQUIRE(p.list.lights.size() == 1);
		CHECK(p.list.lights[0].cosInner > p.list.lights[0].cosOuter);
	}
}

TEST_CASE("a driven ribbon grows from the start of its clip")
{
	Played p;
	p.effect.duration = 3.f;
	Track& t = p.effect.addTrack(TrackType::Ribbon, "sword");
	t.start = 1.f;
	t.end = 2.f;
	t.as<RibbonTrackData>()->trail = 0.8f;
	p.player.bind(&p.effect, &p.assets);
	p.player.seek(0.f);
	p.player.play();
	float longest = 0.f;
	for (int i = 1; i <= 90; ++i) {
		const float x = float(i) / 60.f;
		p.player.advance(1.f / 60.f);
		REQUIRE(p.player.drive("sword", glm::translate(glm::mat4(1.f), glm::vec3(x, 0.f, 0.f))));
		p.collect();
		const ParticleBatch* b = p.ribbon();
		if (!b) continue;
		for (size_t k = 0; k < b->count; ++k) {
			CHECK(p.at(*b, k).pos.x > 0.95f);
			longest = std::max(longest, x - p.at(*b, k).pos.x);
		}
	}
	CHECK(longest > 0.4f);
}

TEST_CASE("a renderer gets the brightest lights when there are too many")
{
	Played p;
	for (int i = 0; i < kMaxLights + 5; ++i) {
		Track& t = p.effect.addTrack(TrackType::Light, "lamp " + std::to_string(i));
		t.start = 0.f;
		t.end = 2.f;
		t.as<LightTrackData>()->intensity = FloatCurve(1.f + float(i));
	}
	p.player.bind(&p.effect, &p.assets);
	p.player.seek(1.f);
	p.collect();
	REQUIRE(p.list.lights.size() == size_t(kMaxLights));
	for (const LightDraw& l : p.list.lights) CHECK(l.color.r >= 5.9f);
}

TEST_CASE("a parameter recolours a light and widens a ribbon in play")
{
	Played p;
	Track& lamp = p.effect.addTrack(TrackType::Light, "lamp");
	lamp.start = 0.f;
	lamp.end = 2.f;
	const uint32_t lampId = lamp.id, bandId = runner(p.effect, 2.f).id;
	Parameter team;
	team.name = "team";
	team.kind = ParameterKind::Color;
	team.links = { { lampId, "track.tint", LinkMode::Replace } };
	Parameter power;
	power.name = "power";
	power.links = { { bandId, "ribbon.width", LinkMode::Multiply, 0.f, 1.f } };
	p.effect.parameters = { team, power };
	p.player.bind(&p.effect, &p.assets);
	p.player.seek(1.f);
	p.collect();
	REQUIRE(p.ribbon());
	const float width = p.at(*p.ribbon(), 0).size;
	CHECK(p.player.setParameter("team", glm::vec3(0.f, 1.f, 0.f)));
	CHECK(p.player.setParameter("power", 0.5f));
	p.collect();
	REQUIRE(p.ribbon());
	CHECK(p.at(*p.ribbon(), 0).size == doctest::Approx(width * 0.5f));
	REQUIRE(p.list.lights.size() == 1);
	CHECK(p.list.lights[0].color.r == doctest::Approx(0.f));
	CHECK(p.list.lights[0].color.g > 0.f);
}
