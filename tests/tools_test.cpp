// What the command-line tools are built on: video and picture output,
// offline sound, and effects as JSON (describe, set, validate, dry run).

#include <doctest/doctest.h>

#include "core/audio.h"
#include "core/inspect.h"
#include "core/player.h"
#include "core/process.h"
#include "core/serialize.h"
#include "core/video.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

using namespace fx;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

fs::path scratch(const char* name)
{
	const fs::path dir = fs::temp_directory_path() / "fxforge_tests";
	fs::create_directories(dir);
	return dir / name;
}

std::string slurp(const fs::path& p)
{
	std::ifstream f(p, std::ios::binary);
	return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

uint64_t be(const std::string& s, size_t at, int bytes)
{
	uint64_t v = 0;
	for (int i = 0; i < bytes; ++i) v = (v << 8) | uint8_t(s[at + size_t(i)]);
	return v;
}

std::vector<uint8_t> solid(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b)
{
	std::vector<uint8_t> px(size_t(w) * h * 4);
	for (size_t i = 0; i < px.size(); i += 4) {
		px[i] = r;
		px[i + 1] = g;
		px[i + 2] = b;
		px[i + 3] = 255;
	}
	return px;
}

const std::string kSamples = FXFORGE_SAMPLES_DIR;

} // namespace

TEST_CASE("a video's format follows its name")
{
	CHECK(VideoWriter::kindOf("a.mov") == "mov");
	CHECK(VideoWriter::kindOf("a.MP4") == "ffmpeg");
	CHECK(VideoWriter::kindOf("clip.gif") == "ffmpeg");
	CHECK(VideoWriter::kindOf("frames/") == "png");
	CHECK(VideoWriter::kindOf("f_%04d.png") == "png");
	CHECK(VideoWriter::kindOf("still.png").empty());
	CHECK(VideoWriter::kindOf("notes.txt").empty());
	CHECK(VideoWriter::kindOf("").empty());
}

TEST_CASE("the .mov writer makes a well-formed QuickTime file with sound")
{
	const fs::path path = scratch("three.mov");
	VideoWriter video;
	VideoOptions o;
	o.fps = 10;
	o.audioRate = 8000;
	std::string error;
	REQUIRE(video.open(path.string(), 32, 16, o, error));
	CHECK(video.takesAudio());
	std::vector<float> tone(800 * 2, 0.25f);
	for (int i = 0; i < 3; ++i) {
		CHECK(video.addFrame(solid(32, 16, uint8_t(80 * i), 40, 200)));
		video.addAudio(tone.data(), 800);
	}
	CHECK(video.frames() == 3);
	REQUIRE(video.close(error));
	CHECK_FALSE(video.isOpen());

	// top level: ftyp, mdat (with a 64-bit size), moov, and nothing left over
	const std::string file = slurp(path);
	std::vector<std::string> atoms;
	size_t at = 0;
	size_t mdatBytes = 0;
	while (at + 8 <= file.size()) {
		uint64_t size = be(file, at, 4);
		const std::string type = file.substr(at + 4, 4);
		if (size == 1) size = be(file, at + 8, 8);
		REQUIRE(size >= 8);
		if (type == "mdat") mdatBytes = size_t(size);
		atoms.push_back(type);
		at += size_t(size);
	}
	CHECK(at == file.size());
	REQUIRE(atoms.size() == 3);
	CHECK(atoms[0] == "ftyp");
	CHECK(atoms[1] == "mdat");
	CHECK(atoms[2] == "moov");
	// three JPEGs and 2400 stereo 16-bit frames
	CHECK(mdatBytes > 16 + 2400 * 4);
	for (const char* tag : { "jpeg", "sowt", "stsz", "co64", "vide", "soun" })
		CHECK(file.find(tag) != std::string::npos);
	size_t jpegs = 0;
	for (size_t i = 0; i + 2 < file.size(); ++i)
		jpegs += uint8_t(file[i]) == 0xFF && uint8_t(file[i + 1]) == 0xD8 && uint8_t(file[i + 2]) == 0xFF;
	CHECK(jpegs == 3);
	fs::remove(path);
}

TEST_CASE("a video refuses what it cannot write")
{
	VideoWriter video;
	std::string error;
	CHECK_FALSE(video.open(scratch("x.avi").string(), 8, 8, {}, error));
	CHECK_FALSE(error.empty());
	CHECK_FALSE(video.open(scratch("x_%d_%d.png").string(), 8, 8, {}, error));
	CHECK_FALSE(video.open(scratch("zero.mov").string(), 0, 8, {}, error));
	// no frames: no file left behind
	const fs::path empty = scratch("empty.mov");
	REQUIRE(video.open(empty.string(), 8, 8, {}, error));
	CHECK_FALSE(video.close(error));
	CHECK_FALSE(fs::exists(empty));
}

TEST_CASE("PNG frames are numbered from 1")
{
	const fs::path dir = scratch("frames");
	fs::remove_all(dir);
	VideoWriter video;
	std::string error;
	REQUIRE(video.open((dir / "f_%03d.png").string(), 8, 8, {}, error));
	CHECK_FALSE(video.takesAudio());
	CHECK(video.addFrame(solid(8, 8, 255, 0, 0)));
	CHECK(video.addFrame(solid(8, 8, 0, 255, 0)));
	CHECK(video.close(error));
	CHECK(fs::exists(dir / "f_001.png"));
	CHECK(fs::exists(dir / "f_002.png"));
	CHECK_FALSE(fs::exists(dir / "f_003.png"));
	fs::remove_all(dir);
}

TEST_CASE("a contact sheet tiles frames and labels them")
{
	std::vector<SheetFrame> frames;
	for (int i = 0; i < 5; ++i) {
		SheetFrame f;
		f.width = 40;
		f.height = 20;
		f.rgba = solid(40, 20, 0, 0, uint8_t(50 * i));
		f.label = "1.5s";
		frames.push_back(f);
	}
	std::vector<uint8_t> sheet;
	uint32_t w = 0, h = 0;
	REQUIRE(composeSheet(frames, 0, sheet, w, h));	// 5 frames: 3 columns, 2 rows
	CHECK(w == 3 * 40 + 2 * 2);
	CHECK(h == 2 * 20 + 2);
	// the last frame sits in row 2, column 2; its far corner keeps its colour
	const size_t px = (size_t(22 + 19) * w + size_t(42 + 39)) * 4;
	CHECK(sheet[px + 2] == 200);
	// the label drew something light near the frame's top left corner
	bool light = false;
	for (uint32_t y = 0; y < 16; ++y)
		for (uint32_t x = 0; x < 40; ++x)
			light = light || sheet[(size_t(y) * w + x) * 4] > 200;
	CHECK(light);

	frames[1].width = 41;	// frames must share one size
	CHECK_FALSE(composeSheet(frames, 0, sheet, w, h));
	CHECK(encodePng(solid(4, 4, 1, 2, 3), 4, 4).size() > 8);
}

TEST_CASE("the offline audio engine mixes on demand")
{
	AudioEngine audio;
	REQUIRE(audio.initOffline(48000));
	CHECK(audio.offline());
	CHECK(audio.sampleRate() == 48000);
	std::vector<float> mix(480 * 2, 1.f);
	CHECK(audio.render(mix.data(), 480) == 480);
	CHECK(mix[0] == 0.f);	// nothing plays yet: silence

	const SoundId id = audio.play(kSamples + "/sounds/impact.wav", 1.f, 1.f, false);
	REQUIRE(id != 0);
	float peak = 0.f;
	for (int block = 0; block < 20; ++block) {
		audio.render(mix.data(), 480);
		for (float s : mix) peak = std::max(peak, std::abs(s));
	}
	CHECK(peak > 0.01f);

	AudioEngine muted;
	muted.init(true);
	CHECK(muted.render(mix.data(), 480) == 0);
}

TEST_CASE("processes run without a shell")
{
#ifndef _WIN32
	std::string out;
	CHECK(runProcess({ "/bin/echo", "a b", "$HOME;ls" }, &out) == 0);
	CHECK(out == "a b $HOME;ls\n");
	CHECK(runProcess({ "/bin/sh", "-c", "exit 3" }) == 3);
	CHECK(runProcess({ "/no/such/program" }) == -1);
	CHECK(runProcess({ "/bin/sh", "-c", "kill -9 $$" }) == 128 + 9);	// killed, not "could not start"
	CHECK(findProgram("sh").find("/sh") != std::string::npos);
#endif
	CHECK(findProgram("no-such-program-fxforge").empty());
}

TEST_CASE("an effect describes itself")
{
	Effect e;
	std::string error;
	REQUIRE(loadEffect(kSamples + "/effects/fireball.fxeffect", e, error));
	const json d = inspect::describeEffect(e);
	CHECK(d["name"] == "Fireball");
	CHECK(d["duration"] == 5.2);
	CHECK(d["stages"].size() == 5);
	CHECK(d["stages"][1]["loop"] == true);
	CHECK(d["stages"][1]["end"] == 1.6);
	CHECK(d["tracks"].size() == e.tracks.size());
	CHECK(d["tracks"][0]["type"] == "particles");
	CHECK(d["tracks"][0]["index"] == 0);

	Track* t = inspect::findTrack(e, "orb core", error);
	REQUIRE(t);
	CHECK(t == inspect::findTrack(e, e.indexOf(t->id), error));
	CHECK(t == inspect::findTrack(e, "#" + std::to_string(t->id), error));
	CHECK(t == inspect::findTrack(e, std::to_string(e.indexOf(t->id)), error));
	CHECK_FALSE(inspect::findTrack(e, 999, error));
	// too many digits for an index or an id: no such track, not an exception
	CHECK_FALSE(inspect::findTrack(e, "99999999999999999999999", error));
	CHECK(error.find("no track") != std::string::npos);
	CHECK_FALSE(inspect::findTrack(e, "#99999999999999999999999", error));
	CHECK_FALSE(inspect::findTrack(e, "no such track", error));
	CHECK(error.find("no track called") != std::string::npos);
}

TEST_CASE("properties are set from JSON and clamped")
{
	Effect e;
	Track& t = e.addTrack(TrackType::Particles, "sparks");
	std::string error;

	REQUIRE(inspect::setProperty(e, &t, "emitter.rate", 120, error));
	CHECK(t.as<ParticleTrackData>()->emitter.rate.constant == 120.f);
	REQUIRE(inspect::setProperty(e, &t, "emitter.rate", 1e9, error));
	CHECK(t.as<ParticleTrackData>()->emitter.rate.constant == 10000.f);	// its max

	REQUIRE(inspect::setProperty(e, &t, "emitter.shape", "ring", error));
	CHECK((t.as<ParticleTrackData>()->emitter.shape == EmitterShape::Ring));
	CHECK_FALSE(inspect::setProperty(e, &t, "emitter.shape", "blob", error));
	CHECK(error.find("ring") != std::string::npos);	// the options are listed

	REQUIRE(inspect::setProperty(e, &t, "track.blend", "alpha", error));
	CHECK((t.blend == BlendMode::Alpha));
	REQUIRE(inspect::setProperty(e, &t, "emitter.worldSpace", false, error));
	CHECK_FALSE(t.as<ParticleTrackData>()->emitter.worldSpace);
	REQUIRE(inspect::setProperty(e, &t, "emitter.texture", "spark", error));
	CHECK(t.as<ParticleTrackData>()->emitter.texture == "spark");

	// curves: keys in any order, a colour without alpha, interpolation names
	REQUIRE(inspect::setProperty(e, &t, "emitter.colorOverLife",
		json::parse(R"({"keys": [[1, [0, 0, 0, 0], "smooth"], [0, [2, 1, 0.5]]]})"), error));
	const ColorCurve& c = t.as<ParticleTrackData>()->emitter.colorOverLife;
	REQUIRE(c.keys.size() == 2);
	CHECK(c.keys[0].time == 0.f);
	CHECK((c.keys[0].value == glm::vec4(2.f, 1.f, 0.5f, 1.f)));
	CHECK((c.keys[1].interp == Interp::Smooth));
	REQUIRE(inspect::setProperty(e, &t, "track.position", json::parse("[1, 2, 3]"), error));
	CHECK((t.transform.position.constant == glm::vec3(1.f, 2.f, 3.f)));
	CHECK_FALSE(t.transform.position.animated());

	// what does not fit leaves the effect as it was
	const Effect before = e;
	CHECK_FALSE(inspect::setProperty(e, &t, "emitter.rate", "fast", error));
	CHECK_FALSE(inspect::setProperty(e, &t, "emitter.colorOverLife", json::parse(R"({"keys": [[0, 1]]})"), error));
	CHECK_FALSE(inspect::setProperty(e, &t, "emitter.colorOverLife", json::parse(R"({"keys": [[0, [1,1,1,1], "wobbly"]]})"), error));
	CHECK_FALSE(inspect::setProperty(e, &t, "emitter.nope", 1, error));
	CHECK_FALSE(inspect::setProperty(e, &t, "#Emission", 1, error));
	CHECK((e == before));

	// the effect's own properties, and what a property reads back as
	REQUIRE(inspect::setProperty(e, nullptr, "effect.duration", 8, error));
	CHECK(e.duration == 8.f);
	const json props = inspect::describeProperties(e, &t);
	bool found = false;
	for (const json& p : props) {
		CHECK(p["kind"] != "section");
		if (p["id"] == "emitter.colorOverLife") {
			found = true;
			CHECK(p["over"] == "life");
			CHECK(p["value"]["keys"].size() == 2);
			CHECK(p["value"]["keys"][1][2] == "smooth");
		}
	}
	CHECK(found);
}

TEST_CASE("the schema lists every track type")
{
	const json s = inspect::schema();
	for (const char* type : { "particles", "baked", "mesh", "sound", "events", "force", "collider" })
		CHECK(s["tracks"].contains(type));
	CHECK(s["tracks"]["particles"].size() > 30);
	CHECK(s["effect"].size() >= 5);
	CHECK(s["builtinTextures"].size() >= 6);
}

TEST_CASE("validation finds what is wrong with an effect")
{
	Effect good;
	std::string error;
	const std::string path = kSamples + "/effects/arcane_burst.fxeffect";
	REQUIRE(loadEffect(path, good, error));
	for (const json& p : inspect::validate(good, path))
		CHECK(p["severity"] != "error");

	Effect bad = good;
	Track* mesh = inspect::findTrack(bad, "crystals", error);
	REQUIRE(mesh);
	mesh->as<MeshTrackData>()->model = "../models/gone.glb";
	Track& late = bad.addTrack(TrackType::Sound, "late");
	late.start = 50.f;
	late.end = 51.f;
	Track& ev = bad.addTrack(TrackType::Events, "cues");
	ev.start = 0.f;
	ev.end = 1.f;
	ev.as<EventTrackData>()->events = { { 5.f, "never", "" } };
	const json problems = inspect::validate(bad, path);
	auto has = [&](const char* severity, const char* text) {
		for (const json& p : problems)
			if (p["severity"] == severity && p["message"].get<std::string>().find(text) != std::string::npos)
				return true;
		return false;
	};
	CHECK(has("error", "gone.glb"));
	CHECK(has("error", "no file"));
	CHECK(has("warning", "never plays"));
	CHECK(has("warning", "never fires"));
	CHECK(inspect::validate(Effect{}, "x.fxeffect").size() >= 1);	// no tracks
}

TEST_CASE("a dry run reports particles and events")
{
	Effect e;
	std::string error;
	const std::string path = kSamples + "/effects/fireball.fxeffect";
	REQUIRE(loadEffect(path, e, error));
	const json run = inspect::simulate(e, path, 30);
	CHECK(run["maxParticles"].get<int>() > 50);
	CHECK(run["problems"].empty());
	// looping stages play one lap, so the run gets to the hit
	REQUIRE(run["events"].size() == 3);
	CHECK(run["events"][0]["name"] == "cast_begin");
	CHECK(run["events"][2]["name"] == "impact");
	CHECK(run["timeline"].size() > 10);
	CHECK(run["timeline"].back()["stage"] == "hit");
}

TEST_CASE("advanceOnce leaves a looping stage after one lap")
{
	Effect e;
	e.duration = 3.f;
	e.loop = false;
	e.addStage(0.f, "in");
	e.stages[size_t(e.addStage(1.f, "hold"))].loop = true;
	e.addStage(2.f, "out");
	EffectPlayer held, once;
	held.bind(&e, nullptr);
	once.bind(&e, nullptr);
	held.play();
	once.play();
	for (int i = 0; i < 150; ++i) {	// 2.5 s
		held.advance(1.f / 60.f);
		once.advanceOnce(1.f / 60.f);
	}
	CHECK(held.stage() == 1);	// still going round
	CHECK(once.stage() == 2);
	CHECK(once.time() == doctest::Approx(2.5f).epsilon(0.02));
}

TEST_CASE("a sheet too large to be a picture is refused")
{
	fx::SheetFrame f;
	f.width = 9000;
	f.height = 1;
	f.rgba.assign(size_t(f.width) * 4, 255);
	std::vector<fx::SheetFrame> frames = { f, f };
	std::vector<uint8_t> rgba;
	uint32_t w = 0, h = 0;
	CHECK_FALSE(fx::composeSheet(frames, 2, rgba, w, h));	// 18002 wide
	CHECK(fx::composeSheet(frames, 1, rgba, w, h));
	CHECK((w == 9000 && h == 4));
}

TEST_CASE("PNG frames keep a percent sign in their folder's name")
{
	const fs::path dir = scratch("frames%20run");
	fs::remove_all(dir);
	std::string error;
	{
		VideoWriter video;
		REQUIRE(video.open(dir.string() + "/", 8, 8, {}, error));
		CHECK(video.addFrame(solid(8, 8, 255, 0, 0)));
		CHECK(video.close(error));
		CHECK(fs::exists(dir / "frame_00001.png"));
	}
	{
		VideoWriter video;
		REQUIRE(video.open((dir / "f_%d.png").string(), 8, 8, {}, error));
		CHECK(video.addFrame(solid(8, 8, 255, 0, 0)));
		CHECK(video.close(error));
		CHECK(fs::exists(dir / "f_1.png"));
	}
	VideoWriter video;
	CHECK_FALSE(video.open((dir / "frame.png").string(), 8, 8, {}, error));	// the % is not in the name
	CHECK_FALSE(video.isOpen());
	fs::remove_all(dir);
}
