// What the study tools count and compare with: pictures, the difference of
// two effects, the cost of a frame, and budgets. No GPU.

#include <doctest/doctest.h>

#include "core/cost.h"
#include "core/inspect.h"
#include "core/picture.h"
#include "core/serialize.h"
#include "core/video.h"
#include "tool/study_tools.h"
#include "tool/tools.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <filesystem>
#include <limits>
#include <string>

using namespace fx;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

Picture plain(uint32_t w, uint32_t h, uint8_t grey)
{
	Picture p;
	p.width = w;
	p.height = h;
	p.rgba.assign(size_t(w) * h * 4, grey);
	for (size_t i = 3; i < p.rgba.size(); i += 4) p.rgba[i] = 255;
	return p;
}

void paint(Picture& p, uint32_t x, uint32_t y, uint8_t grey)
{
	for (size_t c = 0; c < 3; ++c) p.rgba[(size_t(y) * p.width + x) * 4 + c] = grey;
}

Effect sample(const char* name)
{
	Effect e;
	std::string error;
	REQUIRE_MESSAGE(loadEffect(std::string(FXFORGE_SAMPLES_DIR) + "/effects/" + name, e, error), error);
	return e;
}

/// A list of one batch with one sprite, in front of a camera at the origin.
RenderList oneSprite(glm::vec3 at, float size)
{
	RenderList list;
	ParticleVisual p;
	p.pos = at;
	p.size = size;
	list.particles.push_back(p);
	ParticleBatch b;
	b.trackId = 7;
	b.count = 1;
	list.batches.push_back(b);
	return list;
}

FillView squareView()
{
	FillView v;
	v.fov = 90.f;	// a plane at depth 1 shows -1..1
	v.aspect = 1.f;
	return v;
}

std::string refusal(const char* tool, const json& args)
{
	const tool::Tool* t = tool::findTool(tool);
	REQUIRE_MESSAGE(t, tool);
	try {
		t->run(args, tool::Context{});
	} catch (const tool::ToolError& e) {
		return e.what();
	}
	return "";
}

std::string budgetRefusal(const json& budget)
{
	try {
		tool::checkBudget(json::object(), budget);
	} catch (const tool::ToolError& e) {
		return e.what();
	}
	return "";
}

} // namespace

TEST_CASE("two pictures compare by how much and where")
{
	const Picture a = plain(40, 20, 50);
	const PictureDifference same = compare(a, a);
	CHECK(same.changed == 0.f);
	CHECK(same.rms == 0.f);
	CHECK(same.blurredRms == 0.f);
	CHECK(same.boxW == 0);

	Picture b = a;
	paint(b, 10, 5, 250);
	paint(b, 13, 8, 250);
	const PictureDifference d = compare(a, b);
	CHECK(d.changed == doctest::Approx(2.0 / 800.0));
	CHECK(d.boxX == 10);
	CHECK(d.boxY == 5);
	CHECK(d.boxW == 4);
	CHECK(d.boxH == 4);
	CHECK(d.rms > d.mean);
	CHECK(d.blurredRms < d.rms);
	CHECK(d.meanB[0] > d.meanA[0]);

	const Picture shown = differencePicture(a, b);
	REQUIRE(shown.valid());
	CHECK(shown.rgba[0] == 0);
	CHECK(shown.rgba[(5 * 40 + 10) * 4] == 255);
}

TEST_CASE("a spark that moved differs less once blurred than one that is gone")
{
	Picture a = plain(64, 64, 0), moved = a;
	const Picture gone = a;
	for (uint32_t k = 0; k < 4; ++k) {
		paint(a, 30 + k, 30, 255);
		paint(moved, 30 + k, 31, 255);
	}
	CHECK(compare(a, moved).rms > compare(a, gone).rms);
	CHECK(compare(a, moved).blurredRms < compare(a, gone).blurredRms);
}

TEST_CASE("a picture at another size keeps its mean, and is read back from a file")
{
	Picture a = plain(8, 8, 0);
	for (uint32_t y = 0; y < 8; ++y)
		for (uint32_t x = 0; x < 4; ++x) paint(a, x, y, 200);
	const Picture half = resized(a, 4, 4);
	REQUIRE(half.valid());
	CHECK(half.rgba[0] == 200);
	CHECK(half.rgba[3 * 4] == 0);
	CHECK(int(resized(a, 1, 1).rgba[0]) == doctest::Approx(100).epsilon(0.02));

	const fs::path file = fs::temp_directory_path() / "fxforge_study.png";
	REQUIRE(writePng(file.string(), a.rgba, a.width, a.height));
	Picture back;
	std::string error;
	REQUIRE_MESSAGE(loadPicture(file.string(), back, error), error);
	CHECK(back.rgba == a.rgba);
	fs::remove(file);
	CHECK_FALSE(loadPicture(file.string(), back, error));
	CHECK_FALSE(error.empty());
}

TEST_CASE("the difference of two effects is told in properties")
{
	const Effect a = sample("fireball.fxeffect");
	CHECK(inspect::difference(a, a).empty());

	Effect b = a;
	std::string error;
	Track* halo = inspect::findTrack(b, "orb halo", error);
	REQUIRE(halo);
	const uint32_t id = halo->id;
	REQUIRE(inspect::setProperty(b, halo, "emitter.rate", 3, error));
	REQUIRE(inspect::setProperty(b, nullptr, "effect.name", "Other", error));
	b.tracks.erase(b.tracks.begin() + b.indexOf(inspect::findTrack(b, "release smoke", error)->id));

	const json d = inspect::difference(a, b);
	REQUIRE(d["tracks"].size() == 1);
	CHECK(d["tracks"][0]["track"] == "orb halo");
	REQUIRE(d["tracks"][0]["changes"].size() == 1);
	CHECK(d["tracks"][0]["changes"][0]["id"] == "emitter.rate");
	CHECK(d["tracks"][0]["changes"][0]["b"] == 3.0);
	CHECK(d["onlyInA"] == json::array({ "release smoke" }));
	CHECK(d["effect"][0]["b"] == "Other");
	CHECK_FALSE(d.contains("stages"));

	// a track with another id and the same name is still that track
	inspect::findTrack(b, "orb halo", error)->id = id + 1000;
	CHECK(inspect::difference(a, b)["tracks"].size() == 1);
}

TEST_CASE("fill is the share of the picture the sprites cover")
{
	const FillView view = squareView();
	// at depth 1 a sprite one unit wide covers a quarter of the 2x2 picture
	const FrameCost c = frameCost(oneSprite({ 0, 0, -1 }, 1.f), view);
	CHECK(c.fill == doctest::Approx(0.25));
	CHECK(c.overdraw == doctest::Approx(1.0));
	CHECK(c.tracks.at(7).particles == 1);
	CHECK(c.tracks.at(7).fill == doctest::Approx(0.25));

	CHECK(frameCost(oneSprite({ 0, 0, -2 }, 1.f), view).fill == doctest::Approx(0.0625));
	CHECK(frameCost(oneSprite({ 1, 0, -1 }, 1.f), view).fill == doctest::Approx(0.125));	// half of it outside
	CHECK(frameCost(oneSprite({ 0, 0, -1 }, 50.f), view).fill == doctest::Approx(1.0));
	CHECK(frameCost(oneSprite({ 0, 0, 1 }, 1.f), view).fill == 0.f);	// behind the camera
	CHECK(frameCost(oneSprite({ 9, 0, -1 }, 1.f), view).fill == 0.f);
	CHECK(frameCost(RenderList{}, view).overdraw == 0.f);
}

TEST_CASE("sprites over each other are overdraw, side by side they are not")
{
	const FillView view = squareView();
	RenderList list = oneSprite({ 0, 0, -1 }, 1.f);
	list.particles.push_back(list.particles[0]);
	list.batches[0].count = 2;
	CHECK(frameCost(list, view).overdraw == doctest::Approx(2.0));
	list.particles[0].pos.x = -0.5f;
	list.particles[1].pos.x = 0.5f;
	const FrameCost c = frameCost(list, view);
	CHECK(c.fill == doctest::Approx(0.5));
	CHECK(c.overdraw == doctest::Approx(1.0));

	// a streak covers its stretched length
	list = oneSprite({ 0, 0, -1 }, 0.2f);
	const float still = frameCost(list, view).fill;
	list.particles[0].vel = { 3, 0, 0 };
	list.batches[0].orient = ParticleOrient::Velocity;
	list.batches[0].stretch = 1.f;
	CHECK(frameCost(list, view).fill == doctest::Approx(still * 4.f).epsilon(0.02));
}

TEST_CASE("particles only the GPU has are counted, their fill is unknown")
{
	RenderList list = oneSprite({ 0, 0, -1 }, 1.f);
	auto stream = std::make_shared<StreamedParticles>();
	stream->count = 500;
	list.batches[0].count = 0;
	list.batches[0].streamed = stream;
	const FrameCost c = frameCost(list, squareView());
	CHECK(c.tracks.at(7).particles == 500);
	CHECK(c.tracks.at(7).fillUnknown);
	CHECK(c.fill == 0.f);
}

TEST_CASE("a particle with a broken place or size covers nothing")
{
	const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN(), huge = 3e38f;
	const FillView view;
	// place and size both past what a float holds on the way: a lower edge
	// that is no number, an upper one that is
	for (const glm::vec3 pos : { glm::vec3(huge, 0, -1), glm::vec3(0, huge, -1), glm::vec3(inf, 0, -1), glm::vec3(0, 0, -inf), glm::vec3(nan, nan, nan) })
		for (const float size : { 1.f, huge, inf, nan })
			for (const glm::vec3 vel : { glm::vec3(0.f), glm::vec3(huge, huge, 0), glm::vec3(inf, 0, 0), glm::vec3(0, nan, 0) }) {
				RenderList list = oneSprite(pos, size);
				list.batches[0].orient = ParticleOrient::Velocity;
				list.batches[0].stretch = 1.f;
				list.particles[0].vel = vel;
				const FrameCost c = frameCost(list, view);
				CHECK(c.fill == 0.f);
				CHECK(c.overdraw == 0.f);
				CHECK(c.tracks.begin()->second.particles == 1);
			}
}

TEST_CASE("a budget holds times to their 95th percentile and counts to their largest")
{
	const json cost = { { "gpuMs", { { "mean", 1.0 }, { "p95", 2.0 }, { "max", 9.0 } } },
		{ "particles", { { "mean", 100.0 }, { "p95", 150.0 }, { "max", 200.0 } } },
		{ "fill", { { "mean", 1.0 }, { "p95", 1.0 }, { "max", 1.0 } } }, { "textureMB", 4.0 }, { "fillLeavesOut", { "water" } } };
	const json rows = tool::checkBudget(cost, { { "textureMB", 3 }, { "gpuMs", 2 }, { "particles", 199 }, { "fill", 2 } });
	REQUIRE(rows.size() == 4);
	CHECK(rows[0]["metric"] == "gpuMs");
	CHECK(rows[0]["value"] == 2.0);
	CHECK(rows[0]["ok"] == true);
	CHECK(rows[1]["metric"] == "particles");
	CHECK(rows[1]["ok"] == false);
	CHECK(rows[2]["ok"] == true);
	CHECK(rows[2]["leavesOut"] == json::array({ "water" }));
	CHECK(rows[3]["metric"] == "textureMB");
	CHECK(rows[3]["ok"] == false);

	CHECK(budgetRefusal({ { "partcles", 5 } }).find("gpuMs, ") != std::string::npos);
	CHECK(budgetRefusal({ { "particles", "many" } }).find("number") != std::string::npos);
	CHECK(budgetRefusal({ { "particles", -1 } }).find("number") != std::string::npos);
	CHECK_FALSE(budgetRefusal(json::object()).empty());
	CHECK_FALSE(budgetRefusal(5).empty());
}

TEST_CASE("the study tools say what is wrong before they draw anything")
{
	const std::string file = std::string(FXFORGE_SAMPLES_DIR) + "/effects/fireball.fxeffect";
	CHECK(refusal("render_variants", { { "path", file } }).find("vary") != std::string::npos);
	CHECK(refusal("render_variants", { { "path", file }, { "vary", { { "track", "orb halo" }, { "id", "emitter.rat" }, { "values", { 1 } } } } })
		.find("emitter.rate") != std::string::npos);
	CHECK(refusal("render_variants", { { "path", file }, { "vary", { { "id", "emitter.rate" }, { "values", json::array() } } } })
		.find("values") != std::string::npos);
	CHECK(refusal("compare_effects", { { "path", file } }).find("with") != std::string::npos);
	CHECK_FALSE(refusal("compare_effects", { { "path", file }, { "with", "no_such.fxeffect" } }).empty());
	CHECK(refusal("effect_cost", { { "path", file }, { "budget", { { "speed", 1 } } } }).find("speed") != std::string::npos);
	// and without a player they say so
	CHECK(refusal("effect_cost", { { "path", file } }).find("fxplay") != std::string::npos);
}
