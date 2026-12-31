// The Godot export: what it bakes must be what the player draws.

#include <doctest/doctest.h>

#include "core/video.h"
#include "core/godot_export.h"
#include "core/model.h"
#include "core/player.h"
#include "core/serialize.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

using namespace fx;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

const std::string kSamples = FXFORGE_SAMPLES_DIR;

fs::path scratch(const char* name)
{
	const fs::path dir = fs::temp_directory_path() / "fxforge_tests" / "godot";
	fs::create_directories(dir);
	return dir / name;
}

/// A short effect with one emitter over its whole length.
Effect sparks(float duration = 1.5f)
{
	Effect e;
	e.name = "sparks";
	e.duration = duration;
	e.loop = false;
	Track& t = e.addTrack(TrackType::Particles, "sparks");
	t.start = 0.f;
	t.end = duration;
	t.tint = ColorCurve(glm::vec4(1.f, 0.5f, 0.25f, 0.8f));
	EmitterParams& em = t.as<ParticleTrackData>()->emitter;
	em.rate = FloatCurve(60.f);
	em.lifeMin = FloatCurve(0.3f);
	em.lifeMax = FloatCurve(0.6f);
	return e;
}

GodotBundle bake(const Effect& e, GodotExportOptions options = {}, const std::string& baseDir = {})
{
	options.fullFloat = true;	// exact numbers to compare
	AssetCache assets;
	assets.setBaseDir(baseDir);
	GodotBundle b;
	std::string error;
	REQUIRE_MESSAGE(bakeForGodot(e, assets, "test", options, b, error), error);
	return b;
}

struct Cell {
	glm::vec4 posSize, color, turn, extra;
	bool alive() const { return extra.w > 0.5f; }
};

Cell cell(const json& track, const std::vector<uint8_t>& block, int row, int slot)
{
	return { godotTexel(track, block, slot + 1, row * 4), godotTexel(track, block, slot + 1, row * 4 + 1),
		godotTexel(track, block, slot + 1, row * 4 + 2), godotTexel(track, block, slot + 1, row * 4 + 3) };
}

std::vector<Cell> aliveAt(const json& track, const std::vector<uint8_t>& block, int row)
{
	std::vector<Cell> out;
	for (int s = 0; s < track["slots"].get<int>(); ++s) {
		const Cell c = cell(track, block, row, s);
		if (c.alive()) out.push_back(c);
	}
	return out;
}

/// Every clip of a track: its first row and how many rows it stores.
std::vector<std::pair<int, int>> clipsOf(const json& track)
{
	std::vector<std::pair<int, int>> out;
	out.push_back({ track["linear"]["row"].get<int>(), track["linear"]["rows"].get<int>() });
	for (const json& r : track["regions"]) {
		if (r.is_null()) continue;
		for (const char* which : { "intro", "loop" })
			out.push_back({ r[which]["row"].get<int>(), r[which]["rows"].get<int>() });
	}
	return out;
}

} // namespace

TEST_CASE("the straight clip holds what the player draws")
{
	const Effect e = sparks();
	const GodotBundle b = bake(e);
	const json& m = b.manifest;
	CHECK(m["format"] == "fxforge.godot");
	CHECK(m["duration"].get<float>() == doctest::Approx(1.5f));
	REQUIRE(m["tracks"].size() == 1);
	const json& t = m["tracks"][0];
	CHECK(t["type"] == "particles");
	CHECK(t["texture"] == "textures/dot.png");
	REQUIRE(t["slots"].get<int>() > 0);
	CHECK(t["linear"]["frames"].get<int>() == 46);	// 1.5 s at 30, both ends
	CHECK(t["data"]["width"].get<int>() == t["slots"].get<int>() + 1);

	AssetCache assets;
	EffectPlayer player;
	player.bind(&e, &assets);
	RenderList list;
	for (int frame : { 0, 1, 9, 30, 44 }) {
		player.seek(float(frame) / 30.f);
		list.clear();
		player.collect(list);
		const std::vector<Cell> cells = aliveAt(t, b.block, frame);
		REQUIRE(cells.size() == list.particles.size());
		glm::vec3 want(0.f), got(0.f);
		for (const ParticleVisual& v : list.particles) want += v.pos;
		for (const Cell& c : cells) got += glm::vec3(c.posSize);
		CHECK(got.x == doctest::Approx(want.x).epsilon(1e-4));
		CHECK(got.y == doctest::Approx(want.y).epsilon(1e-4));
		CHECK(got.z == doctest::Approx(want.z).epsilon(1e-4));
		// the track's tint and envelope are in each particle's colour
		if (!cells.empty()) {
			const ParticleVisual& v = list.particles[0];
			bool found = false;
			for (const Cell& c : cells) {
				if (glm::distance(glm::vec3(c.posSize), v.pos) > 1e-5f) continue;
				found = true;
				CHECK(c.color.r == doctest::Approx(v.color.r * 1.f));
				CHECK(c.color.g == doctest::Approx(v.color.g * 0.5f));
				CHECK(c.color.a == doctest::Approx(v.color.a * list.batches[0].tint.a));
				CHECK(c.turn.w == doctest::Approx(v.rotation));
			}
			CHECK(found);
		}
	}
	// nothing is drawn once the track has ended
	CHECK(aliveAt(t, b.block, 45).empty());
}

TEST_CASE("a slot stays empty for a row between two particles")
{
	Effect e = sparks(2.f);
	e.stages = { { "in", 0.f, false, 0.f }, { "hold", 0.5f, true, 0.2f }, { "out", 1.5f, false, 0.f } };
	const GodotBundle b = bake(e);
	const json& t = b.manifest["tracks"][0];
	int reused = 0;
	for (const auto& [first, rows] : clipsOf(t)) {
		for (int s = 0; s < t["slots"].get<int>(); ++s) {
			float last = -1.f;	// the random number of the slot's last occupant
			bool gap = true;
			for (int r = 0; r < rows; ++r) {
				const Cell c = cell(t, b.block, first + r, s);
				if (!c.alive()) {
					gap = true;
					continue;
				}
				if (last >= 0.f && c.extra.z != last) {
					CHECK(gap);
					++reused;
				}
				last = c.extra.z;
				gap = false;
			}
		}
	}
	CHECK(reused > 0);	// slots are shared, or the texture would be as wide as the particle count
}

TEST_CASE("a looping stage becomes an intro and a lap that joins up")
{
	Effect e = sparks(2.f);
	e.stages = { { "in", 0.f, false, 0.f }, { "hold", 0.5f, true, 0.2f }, { "out", 1.5f, false, 0.f } };
	const GodotBundle b = bake(e);
	const json& m = b.manifest;
	REQUIRE(m["regions"].size() == 1);
	const json& region = m["regions"][0];
	CHECK(region["stage"] == 1);
	CHECK(region["period"].get<float>() == doctest::Approx(0.8f));
	CHECK(region["loopStart"].get<float>() == doctest::Approx(0.8f));
	const json& t = m["tracks"][0];
	REQUIRE(t["regions"].size() == 1);
	const json& loop = t["regions"][0]["loop"];
	const json& intro = t["regions"][0]["intro"];
	const int frames = loop["frames"].get<int>();
	CHECK(frames == 24);
	CHECK(loop["rows"].get<int>() == frames + 1);

	// What crosses the seam is at the lap's start again, one wrap older.
	const std::vector<Cell> end = aliveAt(t, b.block, loop["row"].get<int>() + frames);
	const std::vector<Cell> start = aliveAt(t, b.block, loop["row"].get<int>());
	REQUIRE(!end.empty());
	for (const Cell& c : end) {
		bool found = false;
		for (const Cell& s : start)
			found = found || (s.extra.z == c.extra.z && s.posSize == c.posSize && s.extra.w == c.extra.w + 1.f);
		CHECK(found);
	}
	size_t wrapped = 0;
	for (const Cell& s : start) wrapped += s.extra.w > 1.5f;
	CHECK(wrapped == end.size());

	// Where the lap takes over, the intro and the lap's newborn together are
	// what the player has in the air.
	AssetCache assets;
	EffectPlayer player;
	player.bind(&e, &assets);
	player.seek(0.5f);
	player.play();
	RenderList list;
	const int first = 24;	// loopStart in frames
	for (int i = 1; i <= first + 3; ++i) player.advance(1.f / 30.f);
	player.collect(list);
	size_t born = 0;
	for (const Cell& c : aliveAt(t, b.block, loop["row"].get<int>() + 3)) born += c.extra.w < 1.5f;
	const size_t old = aliveAt(t, b.block, intro["row"].get<int>() + first + 3).size();
	CHECK(born > 0);
	CHECK(old > 0);
	CHECK(born + old == list.particles.size());
	// the intro ends empty
	CHECK(aliveAt(t, b.block, intro["row"].get<int>() + intro["rows"].get<int>() - 1).empty());
}

TEST_CASE("a looping effect with a crossfade is one loop; a plain loop needs none")
{
	Effect e = sparks(1.f);
	e.loop = true;
	CHECK(bake(e).manifest["regions"].empty());
	e.loopCrossfade = 0.25f;
	const GodotBundle b = bake(e);
	REQUIRE(b.manifest["regions"].size() == 1);
	CHECK(b.manifest["regions"][0]["stage"] == -1);
	CHECK(b.manifest["regions"][0]["period"].get<float>() == doctest::Approx(0.75f));
	CHECK(b.manifest["loopCrossfade"].get<float>() == doctest::Approx(0.25f));
}

TEST_CASE("events, stages and sounds come out sampled and in order")
{
	Effect e = sparks(2.f);
	e.stages = { { "in", 0.f, false, 0.f }, { "hold", 1.f, true, 0.f } };
	Track& ev = e.addTrack(TrackType::Events, "cues");
	ev.start = 0.5f;
	ev.end = 2.f;
	ev.as<EventTrackData>()->events = { { 1.f, "late", "x=1" }, { 0.f, "early", "" }, { 5.f, "never", "" } };
	Track& muted = e.addTrack(TrackType::Particles, "off");
	muted.enabled = false;
	Track& snd = e.addTrack(TrackType::Sound, "boom");
	snd.start = 0.f;
	snd.end = 1.f;
	snd.fadeOut = 0.5f;
	snd.as<SoundTrackData>()->file = "sounds/impact.wav";
	const GodotBundle b = bake(e, {}, kSamples + "/");
	const json& m = b.manifest;
	REQUIRE(m["events"].size() == 2);
	CHECK(m["events"][0]["name"] == "early");
	CHECK(m["events"][0]["time"].get<float>() == doctest::Approx(0.5f));
	CHECK(m["events"][1]["payload"] == "x=1");
	CHECK(m["stages"][0]["end"].get<float>() == doctest::Approx(1.f));
	CHECK(m["stages"][1]["loop"] == true);
	// the disabled track is left out
	REQUIRE(m["tracks"].size() == 2);
	const json& s = m["tracks"][1];
	CHECK(s["type"] == "sound");
	CHECK(s["file"] == "sounds/impact.wav");
	const int count = s["volume"]["count"].get<int>();
	CHECK(count == 31);
	std::vector<float> volume(static_cast<size_t>(count));
	std::memcpy(volume.data(), b.block.data() + s["volume"]["offset"].get<size_t>(), volume.size() * 4);
	CHECK(volume[0] == doctest::Approx(1.f));
	CHECK(volume[22] == doctest::Approx(1.f - (22.f / 30.f - 0.5f) / 0.5f));
	CHECK(volume[30] == doctest::Approx(0.f));
	bool copied = false;
	for (const GodotExportFile& f : b.files) copied = copied || (f.name == "sounds/impact.wav" && !f.source.empty());
	CHECK(copied);
}

TEST_CASE("a mesh track's clips are baked into one animation the model still loads with")
{
	Effect e;
	std::string error;
	REQUIRE(loadEffect(kSamples + "/effects/tentacle_summon.fxeffect", e, error));
	// a speed that changes over the clip is baked into the animation
	for (Track& t : e.tracks)
		if (auto* m = t.as<MeshTrackData>())
			m->speed.keys = { { 0.f, 0.2f, Interp::Linear }, { 1.f, 2.f, Interp::Linear } };
	const GodotBundle b = bake(e, {}, kSamples + "/effects/");
	const json* mesh = nullptr;
	for (const json& t : b.manifest["tracks"])
		if (t["type"] == "mesh" && !mesh) mesh = &t;
	REQUIRE(mesh);
	CHECK((*mesh)["clip"] == "fx");
	const Track* track = e.find((*mesh)["id"].get<uint32_t>());
	REQUIRE(track);
	const auto* data = track->as<MeshTrackData>();

	const GodotExportFile* file = nullptr;
	for (const GodotExportFile& f : b.files)
		if (f.name == (*mesh)["scene"].get<std::string>()) file = &f;
	REQUIRE(file);
	const fs::path path = scratch("baked_tentacle.glb");
	std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(file->bytes.data()), std::streamsize(file->bytes.size()));
	Model baked, source;
	REQUIRE_MESSAGE(baked.load(path.string(), error), error);
	REQUIRE(source.load(kSamples + "/models/tentacle.glb", error));
	REQUIRE(baked.animations.size() == 1);
	CHECK(baked.animations[0].name == "fx");
	CHECK(baked.animations[0].duration == doctest::Approx(track->length()).epsilon(0.001));
	CHECK(baked.vertices.size() == source.vertices.size());
	CHECK(baked.skins.size() == source.skins.size());

	// On a baked key, the pose is the one the player makes from the source.
	REQUIRE(!source.animations.empty());
	const float local = 12.f / 30.f;
	std::vector<NodePose> want = source.restPose(), got = baked.restPose();
	const int a = data->clipA.empty() ? 0 : source.findAnimation(data->clipA);
	REQUIRE(a >= 0);
	auto clipTime = [&](int clip) {
		const float dur = source.animations[size_t(clip)].duration;
		const float at = data->clipOffset + data->speed.integral(local);
		return data->loop ? std::fmod(at, dur) : std::min(at, dur);
	};
	source.sample(a, clipTime(a), want);
	const int clipB = data->clipB.empty() ? -1 : source.findAnimation(data->clipB);
	const float blend = std::clamp(data->clipBlend.eval(local), 0.f, 1.f);
	if (clipB >= 0 && blend > 0.f) {
		std::vector<NodePose> other = source.restPose();
		source.sample(clipB, clipTime(clipB), other);
		Model::blend(want, other, blend);
	}
	baked.sample(0, local, got);
	int moved = 0;
	for (size_t n = 0; n < want.size(); ++n) {
		CHECK(glm::distance(want[n].t, got[n].t) < 1e-4f);
		CHECK(std::abs(glm::dot(want[n].r, got[n].r)) > 0.9999f);
		moved += glm::distance(want[n].t, source.nodes[n].rest.t) > 1e-4f || std::abs(glm::dot(want[n].r, source.nodes[n].rest.r)) < 0.9999f;
	}
	CHECK(moved > 0);

	// the track's own motion and tint: 14 numbers a frame
	CHECK((*mesh)["samples"]["stride"] == 14);
	CHECK((*mesh)["samples"]["count"].get<int>() == int(std::ceil(track->length() * 30.f - 1e-4f)) + 1);
}

TEST_CASE("only sounds, and a model's own buffers and pictures, are copied")
{
	// An effect file can come from anywhere; what it names must not pull
	// other files of the machine into the game's project.
	const fs::path dir = scratch("copies");
	fs::create_directories(dir);
	std::ofstream(dir / "secret.txt") << "not for export, not for export";
	std::ofstream(dir / "fake.wav") << "a text file with a sound's name";
	{
		// one triangle, with its buffer beside it and two things it should not name
		const float tri[9] = { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f };
		std::ofstream(dir / "tri.bin", std::ios::binary).write(reinterpret_cast<const char*>(tri), sizeof tri);
		std::ofstream(dir / "tri.gltf") << R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
			"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],
			"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],
			"bufferViews":[{"buffer":0,"byteLength":36}],"buffers":[{"uri":"tri.bin","byteLength":36}],
			"images":[{"uri":"../copies/secret.txt"},{"uri":"secret.txt"},{"uri":"link.png"}]})";
	}
	// a picture's name on a link that leads out of the model's folder
	const fs::path outside = scratch("copies_outside");
	fs::create_directories(outside);
	std::ofstream(outside / "elsewhere.png") << "somewhere else";
	std::error_code linkError;
	fs::remove(dir / "link.png", linkError);
	fs::create_symlink(outside / "elsewhere.png", dir / "link.png", linkError);
	const bool linked = !linkError;	// Windows may refuse links
	Effect e = sparks(1.f);
	for (const char* file : { "secret.txt", "fake.wav" }) {
		Track& snd = e.addTrack(TrackType::Sound, file);
		snd.start = 0.f;
		snd.end = 1.f;
		snd.as<SoundTrackData>()->file = file;
	}
	Track& mesh = e.addTrack(TrackType::Mesh, "tri");
	mesh.start = 0.f;
	mesh.end = 1.f;
	mesh.as<MeshTrackData>()->model = "tri.gltf";
	const GodotBundle b = bake(e, {}, dir.string() + "/");
	bool model = false, buffer = false;
	for (const GodotExportFile& f : b.files) {
		CHECK(f.name.find("secret") == std::string::npos);
		CHECK(f.source.find("secret") == std::string::npos);
		CHECK(f.name.find("fake") == std::string::npos);
		if (linked) CHECK(f.name.find("link") == std::string::npos);
		model = model || f.name == "models/tri.gltf";
		buffer = buffer || f.name == "models/tri.bin";
	}
	CHECK(model);
	CHECK(buffer);
	for (const json& t : b.manifest["tracks"]) CHECK(t["type"] != "sound");
	CHECK(b.warnings.size() >= 4);	// two sounds left out, two names of the model's refused
}

TEST_CASE("a bundle reads back as it was written")
{
	const GodotBundle b = bake(sparks());
	const fs::path dir = scratch("bundle");
	std::vector<std::string> written;
	std::string error;
	REQUIRE_MESSAGE(writeGodotBundle(b, dir.string(), "sparks", written, error), error);
	REQUIRE(written.size() == 2);
	CHECK(fs::path(written[0]).filename() == "sparks.fxbaked");
	CHECK(fs::exists(dir / "textures" / "dot.png"));
	json manifest;
	std::vector<uint8_t> block;
	REQUIRE_MESSAGE(readGodotBundle(written[0], manifest, block, error), error);
	CHECK(manifest == b.manifest);
	CHECK(block == b.block);
	CHECK_FALSE(readGodotBundle((dir / "textures" / "dot.png").string(), manifest, block, error));
}

TEST_CASE("a parameter's saved value is baked in, once")
{
	Effect plain = sparks();
	plain.tracks[0].tint = ColorCurve(glm::vec4(0.5f, 0.25f, 1.f, 1.f));
	Effect withParameter = sparks();
	withParameter.tracks[0].tint = ColorCurve(glm::vec4(1.f));
	Parameter p;
	p.name = "team";
	p.kind = ParameterKind::Color;
	p.color = { 0.5f, 0.25f, 1.f };
	ParameterLink link;
	link.track = withParameter.tracks[0].id;
	link.property = "track.tint";
	link.mode = LinkMode::Multiply;	// done twice, it would show
	p.links.push_back(link);
	withParameter.parameters.push_back(p);
	const GodotBundle a = bake(plain), b = bake(withParameter);
	CHECK(a.manifest == b.manifest);
	CHECK(a.block == b.block);
}

TEST_CASE("half floats are the default and halve the data")
{
	const Effect e = sparks();
	AssetCache assets;
	GodotBundle half, full;
	std::string error;
	GodotExportOptions options;
	REQUIRE(bakeForGodot(e, assets, "t", options, half, error));
	options.fullFloat = true;
	REQUIRE(bakeForGodot(e, assets, "t", options, full, error));
	CHECK(half.manifest["tracks"][0]["data"]["format"] == "rgbah");
	CHECK(full.manifest["tracks"][0]["data"]["format"] == "rgbaf");
	CHECK(half.block.size() * 2 == full.block.size());
	const glm::vec4 a = godotTexel(half.manifest["tracks"][0], half.block, 1, 20 * 4);
	const glm::vec4 c = godotTexel(full.manifest["tracks"][0], full.block, 1, 20 * 4);
	CHECK(a.x == doctest::Approx(c.x).epsilon(0.002));
	CHECK(a.w == doctest::Approx(c.w).epsilon(0.002));
	options.fps = 0.f;
	CHECK_FALSE(bakeForGodot(e, assets, "t", options, half, error));
}

TEST_CASE("a decal is baked as samples of its box, with a picture per tile it shows")
{
	Effect e;
	e.duration = 1.f;
	e.loop = false;
	Track& t = e.addTrack(TrackType::Decal, "mark");
	t.end = 1.f;
	t.tint = ColorCurve(glm::vec4(1.f, 0.5f, 0.25f, 0.8f));
	t.transform.position = Vec3Curve(glm::vec3(1.f, 0.f, 2.f));
	t.transform.scale = Vec3Curve(glm::vec3(2.f, 1.f, 1.f));
	DecalTrackData& d = *t.as<DecalTrackData>();
	d.size = { 2.f, 1.f, 3.f };
	d.tilesX = 2;
	d.tilesY = 2;
	d.frame.keys = { { 0.f, 1.f, Interp::Step }, { 0.5f, 3.f, Interp::Step } };
	d.erosion = FloatCurve(0.5f);

	const GodotBundle b = bake(e);
	REQUIRE(b.manifest["tracks"].size() == 1);
	const json& j = b.manifest["tracks"][0];
	CHECK(j["type"] == "decal");
	CHECK(j["glow"] == false);
	REQUIRE(j["textures"].size() == 2);	// tiles 1 and 3, no others
	for (const json& file : j["textures"])
		CHECK(std::any_of(b.files.begin(), b.files.end(), [&](const GodotExportFile& f) { return f.name == file.get<std::string>(); }));

	const int count = j["samples"]["count"], stride = j["samples"]["stride"];
	CHECK(count == 31);
	REQUIRE(stride == 15);
	std::vector<float> first(static_cast<size_t>(stride)), last(static_cast<size_t>(stride));
	const size_t at = j["samples"]["offset"];
	std::memcpy(first.data(), b.block.data() + at, size_t(stride) * sizeof(float));
	std::memcpy(last.data(), b.block.data() + at + size_t(stride * (count - 1)) * sizeof(float), size_t(stride) * sizeof(float));
	CHECK(first[0] == doctest::Approx(1.f));	// position
	CHECK(first[2] == doctest::Approx(2.f));
	CHECK(first[6] == doctest::Approx(1.f));	// quaternion w
	CHECK(first[7] == doctest::Approx(4.f));	// size times scale
	CHECK(first[9] == doctest::Approx(3.f));
	CHECK(first[13] == doctest::Approx(0.8f));	// alpha
	CHECK(first[14] == 0.f);	// the first of the two pictures
	CHECK(last[14] == 1.f);

	// what Godot's decals cannot do is said, not dropped in silence
	CHECK(std::any_of(b.warnings.begin(), b.warnings.end(),
		[](const std::string& w) { return w.find("erosion") != std::string::npos; }));
}

TEST_CASE("a decal's maps are baked beside its picture, for each tile")
{
	const fs::path file = scratch("decal_map.png");
	// two tiles, one pixel each: leaning right and up, then flat
	const std::vector<uint8_t> png = encodePng({ 218, 218, 128, 90, 128, 128, 255, 255 }, 2, 1);
	std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
	Effect e;
	e.duration = 1.f;
	Track& t = e.addTrack(TrackType::Decal, "crack");
	t.end = 1.f;
	t.blend = BlendMode::Alpha;
	DecalTrackData& d = *t.as<DecalTrackData>();
	d.tilesX = 2;
	d.frame = FloatCurve(0.f);
	d.reliefMap = d.surfaceMap = d.glowMap = file.string();
	d.lit = true;
	d.depth = 0.1f;
	d.roughness = 0.5f;
	d.glow.keys = { { 0.f, 0.f }, { 1.f, 3.f } };

	auto pixel = [](const GodotBundle& b, const char* list) {
		const std::string name = b.manifest["tracks"][0][list][0];
		const auto it = std::find_if(b.files.begin(), b.files.end(), [&](const GodotExportFile& f) { return f.name == name; });
		REQUIRE(it != b.files.end());
		const fs::path out = scratch((std::string("decal_map_") + list + ".png").c_str());
		std::ofstream(out, std::ios::binary).write(reinterpret_cast<const char*>(it->bytes.data()), std::streamsize(it->bytes.size()));
		AssetCache decode;
		const auto image = decode.texture(out.string());
		REQUIRE(image);
		CHECK(image->width == 1);
		return glm::ivec4(image->rgba[0], image->rgba[1], image->rgba[2], image->rgba[3]);
	};
	GodotBundle b = bake(e);
	const json& j = b.manifest["tracks"][0];
	CHECK(j["samples"]["stride"] == 15);	// older copies of the addon read this
	CHECK(j["emission"].size() == j["samples"]["count"]);
	CHECK(j["emission"].back().get<float>() == doctest::Approx(3.f));
	CHECK(pixel(b, "normals").x > 200);
	CHECK(pixel(b, "normals").y > 200);
	CHECK(pixel(b, "normals").w == 255);
	CHECK(pixel(b, "orms") == glm::ivec4(218, 109, 128, 255));	// roughness halved
	CHECK(pixel(b, "emissions") == glm::ivec4(218, 218, 128, 255));
	CHECK(std::any_of(b.warnings.begin(), b.warnings.end(),
		[](const std::string& w) { return w.find("no depth") != std::string::npos; }));

	// a mirrored slope leans the other way
	t.transform.scale = Vec3Curve(glm::vec3(-1.f, 1.f, 1.f));
	b = bake(e);
	CHECK(pixel(b, "normals").x < 56);
	CHECK(pixel(b, "normals").y > 200);

	// unlit, the relief and the surface have nothing to do; the glow has
	t.transform.scale = Vec3Curve(glm::vec3(1.f));
	d.lit = false;
	b = bake(e);
	CHECK_FALSE(b.manifest["tracks"][0].contains("normals"));
	CHECK_FALSE(b.manifest["tracks"][0].contains("orms"));
	CHECK(b.manifest["tracks"][0].contains("emissions"));

	// Godot has one emission, and an additive decal's own light takes it
	t.blend = BlendMode::Additive;
	b = bake(e);
	CHECK_FALSE(b.manifest["tracks"][0].contains("emissions"));
	CHECK(std::any_of(b.warnings.begin(), b.warnings.end(),
		[](const std::string& w) { return w.find("take no maps") != std::string::npos; }));
}

TEST_CASE("an additive decal glows, and a multiplying one is warned about")
{
	Effect e;
	e.duration = 1.f;
	e.addTrack(TrackType::Decal, "glow").blend = BlendMode::Additive;
	e.addTrack(TrackType::Decal, "stain").blend = BlendMode::Multiply;
	const GodotBundle b = bake(e);
	REQUIRE(b.manifest["tracks"].size() == 2);
	CHECK(b.manifest["tracks"][0]["glow"] == true);
	CHECK(b.manifest["tracks"][1]["glow"] == false);
	// the same texture, but the glow's picture is premultiplied: its own file
	CHECK(b.manifest["tracks"][0]["textures"][0] != b.manifest["tracks"][1]["textures"][0]);
	CHECK(std::any_of(b.warnings.begin(), b.warnings.end(),
		[](const std::string& w) { return w.find("multiply") != std::string::npos; }));
}

// Godot's decals have no mirroring of their own: a mirrored box is a turned one
// with a mirrored picture.
TEST_CASE("a mirrored decal gets a mirrored picture")
{
	Effect e;
	e.duration = 1.f;
	Track& plain = e.addTrack(TrackType::Decal, "plain");
	plain.as<DecalTrackData>()->texture = "billow";
	Track& mirrored = e.addTrack(TrackType::Decal, "mirrored");
	mirrored.as<DecalTrackData>()->texture = "billow";
	mirrored.transform.scale = Vec3Curve(glm::vec3(-1.f, 1.f, 1.f));
	const GodotBundle b = bake(e);
	REQUIRE(b.manifest["tracks"].size() == 2);
	auto picture = [&](int track) {
		const std::string name = b.manifest["tracks"][size_t(track)]["textures"][0];
		const auto it = std::find_if(b.files.begin(), b.files.end(), [&](const GodotExportFile& f) { return f.name == name; });
		REQUIRE(it != b.files.end());
		return it->bytes;
	};
	AssetCache decode;
	auto pixels = [&](int track) {
		const fs::path file = scratch(track == 0 ? "decal_plain.png" : "decal_mirrored.png");
		const std::vector<uint8_t> png = picture(track);
		std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
		const auto image = decode.texture(file.string());
		REQUIRE(image);
		return *image;
	};
	const auto straight = pixels(0), flipped = pixels(1);
	REQUIRE(straight.width == flipped.width);
	REQUIRE(straight.rgba.size() == flipped.rgba.size());
	CHECK(straight.rgba != flipped.rgba);
	std::vector<uint8_t> back = flipped.rgba;
	for (size_t row = 0; row < back.size(); row += size_t(flipped.width) * 4)
		for (size_t x = 0; x < size_t(flipped.width); ++x)
			std::memcpy(&back[row + x * 4], &flipped.rgba[row + (size_t(flipped.width) - 1 - x) * 4], 4);
	CHECK((back == straight.rgba));
}

TEST_CASE("every way a decal changes in Godot is warned about, and the right way")
{
	Effect e;
	e.duration = 1.f;
	e.addTrack(TrackType::Decal, "hard").blend = BlendMode::Cutout;
	e.addTrack(TrackType::Decal, "pre").blend = BlendMode::Premultiplied;
	const fs::path tiny = scratch("tiny_decal.png");
	const std::vector<uint8_t> png = encodePng(std::vector<uint8_t>(2 * 2 * 4, 255), 2, 2);
	std::ofstream(tiny, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
	DecalTrackData& d = *e.addTrack(TrackType::Decal, "fine").as<DecalTrackData>();
	d.texture = tiny.string();
	d.tilesX = 8;
	const GodotBundle b = bake(e);
	auto warned = [&](const char* track, const char* about) {
		return std::any_of(b.warnings.begin(), b.warnings.end(), [&](const std::string& w) {
			return w.rfind(std::string(track) + ":", 0) == 0 && w.find(about) != std::string::npos;
		});
	};
	CHECK(warned("hard", "cutout"));
	CHECK(warned("pre", "premultiplied"));
	CHECK(warned("fine", "fewer pixels than"));
}

// Godot fades by (cos + 1) / 2, so 0.5 is where a wall stops taking the decal.
TEST_CASE("a decal with a slope limit leaves walls clean in Godot")
{
	Effect e;
	e.duration = 1.f;
	for (float slope : { 0.f, 70.f, 89.f, 90.f })
		e.addTrack(TrackType::Decal, std::to_string(int(slope))).as<DecalTrackData>()->maxSlope = slope;
	const GodotBundle b = bake(e);
	REQUIRE(b.manifest["tracks"].size() == 4);
	for (size_t i = 0; i < 3; ++i) {
		const float fade = b.manifest["tracks"][i]["normalFade"];
		CHECK(fade >= 0.5f);
		CHECK(fade < 1.f);
	}
	CHECK(b.manifest["tracks"][3]["normalFade"] == 0.f);	// no limit: Godot fades nothing at 0
}
