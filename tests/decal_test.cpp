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
	glm::vec3 apply(const glm::mat4& m, const glm::vec3& p) { return glm::vec3(m * glm::vec4(p, 1.f)); }
}

TEST_CASE("a new decal track lies flat and covers what is under it")
{
	Effect e;
	Track& t = e.addTrack(TrackType::Decal);
	CHECK(std::string(toString(t.type())) == "decal");
	CHECK((t.blend == BlendMode::Alpha));
	CHECK_FALSE(t.affector());
	REQUIRE(t.as<DecalTrackData>());
	CHECK(t.as<DecalTrackData>()->texture == "scorch");
}

TEST_CASE("decal tracks survive a save and load")
{
	Effect e;
	Track& t = e.addTrack(TrackType::Decal, "mark");
	DecalTrackData& d = *t.as<DecalTrackData>();
	d.texture = "ring";
	d.size = { 3.f, 0.5f, 4.f };
	d.tilesX = 4;
	d.tilesY = 2;
	d.frame.keys = { { 0.f, 0.f, Interp::Linear }, { 1.f, 7.f, Interp::Linear } };
	d.erosion = FloatCurve(0.25f);
	d.softEdge = 0.3f;
	d.lit = true;
	d.meshes = false;
	d.maxSlope = 40.f;
	d.reliefMap = "a_relief.png";
	d.surfaceMap = "a_surface.png";
	d.glowMap = "a_glow.png";
	d.relief = 2.f;
	d.depth = 0.12f;
	d.roughness = 0.4f;
	d.glow.keys = { { 0.f, 0.f, Interp::Linear }, { 1.f, 3.f, Interp::Linear } };

	Effect back;
	std::string error;
	REQUIRE_MESSAGE(fromJson(toJson(e), back, error), error);
	REQUIRE(back.tracks.size() == 1);
	CHECK(back.tracks[0] == e.tracks[0]);
}

TEST_CASE("a damaged decal is read with values a renderer can use")
{
	Effect e;
	e.addTrack(TrackType::Decal);
	nlohmann::json j = toJson(e);
	nlohmann::json& d = j["tracks"][0]["data"];
	d["size"] = { -1.0, 0.0, 1e30 };
	d["tilesX"] = 0;
	d["tilesY"] = 1000;
	d["maxSlope"] = 500.0;
	d["depth"] = -3.0;
	d["roughness"] = 7.0;
	d["relief"] = 1e30;
	Effect back;
	std::string error;
	REQUIRE_MESSAGE(fromJson(j, back, error), error);
	const DecalTrackData& r = *back.tracks[0].as<DecalTrackData>();
	CHECK(r.size.x > 0.f);
	CHECK(r.size.y > 0.f);
	CHECK(r.size.z <= 1000.f);
	CHECK(r.tilesX == 1);
	CHECK(r.tilesY == 64);
	CHECK(r.maxSlope <= 90.f);
	CHECK(r.depth == 0.f);
	CHECK(r.roughness == 1.f);
	CHECK(r.relief <= 10.f);
}

TEST_CASE("a decal saved before surface maps has none")
{
	Effect e;
	e.addTrack(TrackType::Decal);
	nlohmann::json j = toJson(e);
	for (const char* key : { "reliefMap", "surfaceMap", "glowMap", "relief", "depth", "roughness", "glow" })
		REQUIRE(j["tracks"][0]["data"].erase(key) == 1);
	Effect back;
	std::string error;
	REQUIRE_MESSAGE(fromJson(j, back, error), error);
	CHECK(back.tracks[0] == e.tracks[0]);
}

TEST_CASE("a decal's surface maps reach the renderer, and a missing one is left out and reported")
{
	Effect e;
	e.duration = 1.f;
	Track& t = e.addTrack(TrackType::Decal);
	DecalTrackData& d = *t.as<DecalTrackData>();
	d.reliefMap = "smoke";	// any picture will do
	d.surfaceMap = "no_such_file.png";
	d.glowMap = "glow";
	d.depth = 0.1f;
	d.glow.keys = { { 0.f, 0.f, Interp::Linear }, { 1.f, 4.f, Interp::Linear } };
	AssetCache assets;
	EffectPlayer player;
	player.bind(&e, &assets);
	player.seek(0.5f);
	RenderList list;
	player.collect(list);
	REQUIRE(list.decals.size() == 1);
	CHECK(list.decals[0].reliefMap == "smoke");
	CHECK(list.decals[0].surfaceMap.empty());
	CHECK(list.decals[0].glowMap == "glow");
	CHECK(list.decals[0].depth == doctest::Approx(0.1f));
	CHECK(list.decals[0].glow == doctest::Approx(2.f));
	REQUIRE(player.problems().count(t.id) == 1);
	CHECK(player.problems().at(t.id) == "missing no_such_file.png");
}

TEST_CASE("validation says when a decal's maps cannot show")
{
	Effect e;
	e.duration = 1.f;
	DecalTrackData& d = *e.addTrack(TrackType::Decal).as<DecalTrackData>();
	AssetCache assets;
	const size_t before = inspect::validate(e, "").size();
	d.depth = 0.1f;	// with no heights to go by
	CHECK(inspect::validate(e, "").size() == before + 1);
	d.reliefMap = "smoke";
	d.lit = true;
	const nlohmann::json now = inspect::validate(e, "");
	for (const nlohmann::json& issue : now)
		CHECK(issue["message"].get<std::string>().find("lit is off") == std::string::npos);
	d.lit = false;
	CHECK(inspect::validate(e, "").size() == now.size() + 1);
}

TEST_CASE("collect places a decal's box by its size and transform")
{
	Effect e;
	e.duration = 2.f;
	Track& t = e.addTrack(TrackType::Decal);
	t.start = 0.5f;
	t.end = 1.5f;
	t.fadeIn = 0.5f;
	t.tint = ColorCurve(glm::vec4(0.5f, 0.25f, 1.f, 0.8f));
	t.transform.position = Vec3Curve(glm::vec3(1.f, 0.f, 2.f));
	t.transform.scale = Vec3Curve(glm::vec3(2.f, 1.f, 1.f));
	DecalTrackData& d = *t.as<DecalTrackData>();
	d.size = { 2.f, 1.f, 3.f };
	d.tilesX = d.tilesY = 2;
	d.frame = FloatCurve(5.f);

	EffectPlayer player;
	player.bind(&e, nullptr);
	RenderList list;
	player.seek(0.25f);
	player.collect(list);
	CHECK(list.decals.empty());

	player.seek(0.75f);	// halfway up the fade in
	list.clear();
	player.collect(list);
	REQUIRE(list.decals.size() == 1);
	const DecalDraw& draw = list.decals[0];
	CHECK(draw.trackId == t.id);
	CHECK(draw.texture == "scorch");
	CHECK(draw.color.a == doctest::Approx(0.4f));
	CHECK(draw.frame == doctest::Approx(1.f));	// 5 wraps round the atlas's 4 tiles
	const glm::vec3 corner = apply(draw.world, { 0.5f, 0.5f, 0.5f });
	CHECK(corner.x == doctest::Approx(3.f));	// 1 + 0.5 * 2 * 2
	CHECK(corner.y == doctest::Approx(0.5f));
	CHECK(corner.z == doctest::Approx(3.5f));

	list.clear();
	player.collect(list, glm::translate(glm::mat4(1.f), glm::vec3(0.f, 0.f, 10.f)));
	REQUIRE(list.decals.size() == 1);
	CHECK(apply(list.decals[0].world, glm::vec3(0.f)).z == doctest::Approx(12.f));
}

TEST_CASE("a driven decal goes where it is driven, and a hidden one nowhere")
{
	Effect e;
	Track& t = e.addTrack(TrackType::Decal, "mark");
	EffectPlayer player;
	player.bind(&e, nullptr);
	REQUIRE(player.drive("mark", glm::translate(glm::mat4(1.f), glm::vec3(4.f, 0.f, 0.f))));
	RenderList list;
	player.collect(list);
	REQUIRE(list.decals.size() == 1);
	CHECK(apply(list.decals[0].world, glm::vec3(0.f)).x == doctest::Approx(4.f));

	t.enabled = false;
	list.clear();
	player.collect(list);
	CHECK(list.decals.empty());
}

TEST_CASE("a decal has properties and a description")
{
	Effect e;
	Track& t = e.addTrack(TrackType::Decal);
	const std::vector<Property> props = trackProperties(t);
	for (const char* id : { "decal.texture", "decal.size", "decal.tilesX", "decal.tilesY", "decal.frame", "decal.erosion",
			 "decal.softEdge", "decal.lit", "decal.meshes", "decal.maxSlope", "decal.reliefMap", "decal.relief", "decal.depth",
			 "decal.surfaceMap", "decal.roughness", "decal.glowMap", "decal.glow", "track.tint", "track.blend", "track.position" })
		CHECK_MESSAGE(findProperty(props, id) != nullptr, std::string(id));
	const nlohmann::json j = inspect::describeEffect(e);
	CHECK(j["tracks"][0]["type"] == "decal");
	CHECK(j["tracks"][0]["texture"] == "scorch");
	CHECK(j["tracks"][0]["blend"] == "alpha");
}

// Effect files come from anywhere, and the Godot export cuts the tile out of
// the image: an index outside the atlas would read past it.
TEST_CASE("a tile curve far outside the atlas still names a tile of it")
{
	for (float wild : { 1e30f, -1e30f, 3.4e38f, -7.f, -1e-9f, 1e9f }) {
		Effect e;
		e.duration = 0.1f;
		DecalTrackData& d = *e.addTrack(TrackType::Decal).as<DecalTrackData>();
		d.tilesX = 3;
		d.tilesY = 3;
		d.frame = FloatCurve(wild);
		EffectPlayer player;
		player.bind(&e, nullptr);
		RenderList list;
		player.collect(list);
		REQUIRE(list.decals.size() == 1);
		const float tile = list.decals[0].frame;
		CHECK_MESSAGE((tile >= 0.f && tile <= 8.f && tile == std::floor(tile)), wild, " gave ", tile);
	}
	CHECK(atlasTile(-1.f, 9) == 8);
	CHECK(atlasTile(10.5f, 9) == 1);
	CHECK(atlasTile(std::numeric_limits<float>::quiet_NaN(), 9) == 0);
}

TEST_CASE("a simulation counts the decals showing at each time")
{
	Effect e;
	e.duration = 1.f;
	e.addTrack(TrackType::Decal).end = 0.5f;
	const nlohmann::json run = inspect::simulate(e, "", 10);
	CHECK(run["timeline"].front()["decals"] == 1);
	CHECK(run["timeline"].back()["decals"] == 0);
}
