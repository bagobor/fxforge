#include "core/godot_export.h"

#include "core/model.h"
#include "core/parameters.h"
#include "core/particles.h"
#include "core/player.h"
#include "core/video.h"

#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <unordered_map>

namespace fs = std::filesystem;
using nlohmann::json;

namespace fx {

namespace {

// ---- small helpers ----------------------------------------------------------

float finiteOr0(float v) { return std::isfinite(v) ? v : 0.f; }

/// A time as the manifest holds it: the float's nearest microsecond as a
/// double. A float widened as it is (0.6 becoming 0.60000002384) would sit
/// a hair off the times a game counts up in doubles, and a time that lands
/// between the two would be on the wrong side of a stage's start.
double seconds(float t)
{
	return std::round(double(t) * 1e6) / 1e6;
}

std::string slug(const std::string& s)
{
	std::string out;
	for (char c : s) {
		if (std::isalnum(static_cast<unsigned char>(c))) out += char(std::tolower(static_cast<unsigned char>(c)));
		else if (!out.empty() && out.back() != '_') out += '_';
	}
	while (!out.empty() && out.back() == '_') out.pop_back();
	return out.empty() ? "x" : out;
}

/// A file name Godot and every file system take: letters, digits, dot, dash
/// and underscore.
std::string safeFileName(const std::string& path)
{
	std::string name = fs::path(path).filename().string();
	for (char& c : name)
		if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-' && c != '_') c = '_';
	while (!name.empty() && name.front() == '.') name.erase(name.begin());
	return name.empty() ? "file" : name;
}

std::string lowerExtension(const std::string& path)
{
	std::string ext = fs::path(path).extension().string();
	std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
	return ext;
}

bool readFile(const std::string& path, std::vector<uint8_t>& out)
{
	std::ifstream f(path, std::ios::binary);
	if (!f) return false;
	out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
	return true;
}

size_t pad4(std::vector<uint8_t>& bytes, uint8_t with = 0)
{
	while (bytes.size() % 4) bytes.push_back(with);
	return bytes.size();
}

size_t appendFloats(std::vector<uint8_t>& block, const std::vector<float>& values)
{
	const size_t at = pad4(block);
	block.resize(at + values.size() * sizeof(float));
	if (!values.empty()) std::memcpy(block.data() + at, values.data(), values.size() * sizeof(float));
	return at;
}

void putU32(std::vector<uint8_t>& out, uint32_t v)
{
	for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i)));
}

uint32_t getU32(const std::vector<uint8_t>& in, size_t at)
{
	return uint32_t(in[at]) | uint32_t(in[at + 1]) << 8 | uint32_t(in[at + 2]) << 16 | uint32_t(in[at + 3]) << 24;
}

std::string base64(const std::vector<uint8_t>& in)
{
	static const char* const kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((in.size() + 2) / 3 * 4);
	for (size_t i = 0; i < in.size(); i += 3) {
		const uint32_t b0 = in[i];
		const uint32_t b1 = i + 1 < in.size() ? in[i + 1] : 0;
		const uint32_t b2 = i + 2 < in.size() ? in[i + 2] : 0;
		const uint32_t v = b0 << 16 | b1 << 8 | b2;
		out += kDigits[v >> 18 & 63];
		out += kDigits[v >> 12 & 63];
		out += i + 1 < in.size() ? kDigits[v >> 6 & 63] : '=';
		out += i + 2 < in.size() ? kDigits[v & 63] : '=';
	}
	return out;
}

// ---- glTF files as JSON -------------------------------------------------------

constexpr uint32_t kGlbMagic = 0x46546C67;	// "glTF"
constexpr uint32_t kGlbJson = 0x4E4F534A;	// "JSON"
constexpr uint32_t kGlbBin = 0x004E4942;	// "BIN\0"

struct GltfFile {
	json doc;
	std::vector<uint8_t> bin;	///< a .glb's own buffer
	bool binary = false;
	bool hasBin = false;
};

bool readGltf(const std::string& path, GltfFile& out, std::string& error)
{
	std::vector<uint8_t> bytes;
	if (!readFile(path, bytes)) {
		error = "cannot read " + path;
		return false;
	}
	out = GltfFile();
	out.binary = bytes.size() >= 12 && getU32(bytes, 0) == kGlbMagic;
	if (out.binary) {
		size_t at = 12;
		bool haveJson = false;
		while (at + 8 <= bytes.size()) {
			const size_t length = getU32(bytes, at);
			const uint32_t type = getU32(bytes, at + 4);
			at += 8;
			if (length > bytes.size() - at) break;
			if (type == kGlbJson && !haveJson) {
				out.doc = json::parse(bytes.begin() + long(at), bytes.begin() + long(at + length), nullptr, false);
				haveJson = true;
			} else if (type == kGlbBin && !out.hasBin) {
				out.bin.assign(bytes.begin() + long(at), bytes.begin() + long(at + length));
				out.hasBin = true;
			}
			at += length;
		}
		if (!haveJson) out.doc = json(json::value_t::discarded);
	} else {
		out.doc = json::parse(bytes.begin(), bytes.end(), nullptr, false);
	}
	if (out.doc.is_discarded() || !out.doc.is_object()) {
		error = path + " is not a glTF file";
		return false;
	}
	return true;
}

/// The files a glTF names beside itself (buffers and images), as written.
std::vector<std::string> gltfSideFiles(const json& doc)
{
	std::vector<std::string> out;
	for (const char* list : { "buffers", "images" }) {
		if (!doc.contains(list) || !doc[list].is_array()) continue;
		for (const json& item : doc[list]) {
			if (!item.is_object() || !item.contains("uri") || !item["uri"].is_string()) continue;
			const std::string uri = item["uri"].get<std::string>();
			if (uri.rfind("data:", 0) == 0 || uri.empty()) continue;
			out.push_back(uri);
		}
	}
	return out;
}

} // namespace

bool rewriteGltfAnimation(const std::string& sourcePath, const std::vector<float>& times,
	const std::vector<GltfBakedNode>& nodes, std::vector<uint8_t>& out, bool& binary, std::string& error)
{
	GltfFile file;
	if (!readGltf(sourcePath, file, error)) return false;
	binary = file.binary;
	json& doc = file.doc;
	const size_t count = times.size();

	// The numbers: the times, then each node's translations, rotations and scales.
	std::vector<float> data(times);
	struct Range {
		size_t offset;	///< in bytes from the start of `data`
		const char* type;
	};
	std::vector<Range> ranges;	// three per node
	for (const GltfBakedNode& n : nodes) {
		if (n.translation.size() != count || n.rotation.size() != count || n.scale.size() != count) {
			error = "a baked node has the wrong number of keys";
			return false;
		}
		ranges.push_back({ data.size() * 4, "VEC3" });
		for (const glm::vec3& v : n.translation) data.insert(data.end(), { v.x, v.y, v.z });
		ranges.push_back({ data.size() * 4, "VEC4" });
		for (const glm::vec4& v : n.rotation) data.insert(data.end(), { v.x, v.y, v.z, v.w });
		ranges.push_back({ data.size() * 4, "VEC3" });
		for (const glm::vec3& v : n.scale) data.insert(data.end(), { v.x, v.y, v.z });
	}
	std::vector<uint8_t> bytes(data.size() * 4);
	if (!bytes.empty()) std::memcpy(bytes.data(), data.data(), bytes.size());

	doc.erase("animations");
	if (!nodes.empty() && count > 0) {
		for (const char* list : { "buffers", "bufferViews", "accessors" })
			if (!doc.contains(list) || !doc[list].is_array()) doc[list] = json::array();
		// A .glb's own buffer takes the numbers; any other file gets a new
		// buffer written into the JSON.
		size_t buffer = 0, base = 0;
		const bool own = file.binary && file.hasBin && !doc["buffers"].empty() && doc["buffers"][0].is_object()
			&& !doc["buffers"][0].contains("uri");
		if (own) {
			base = pad4(file.bin);
			file.bin.insert(file.bin.end(), bytes.begin(), bytes.end());
			doc["buffers"][0]["byteLength"] = file.bin.size();
		} else {
			buffer = doc["buffers"].size();
			doc["buffers"].push_back({ { "byteLength", bytes.size() },
				{ "uri", "data:application/octet-stream;base64," + base64(bytes) } });
		}
		const size_t view = doc["bufferViews"].size();
		doc["bufferViews"].push_back({ { "buffer", buffer }, { "byteOffset", base }, { "byteLength", bytes.size() } });
		const size_t input = doc["accessors"].size();
		doc["accessors"].push_back({ { "bufferView", view }, { "byteOffset", 0 }, { "componentType", 5126 },
			{ "count", count }, { "type", "SCALAR" },
			{ "min", { *std::min_element(times.begin(), times.end()) } },
			{ "max", { *std::max_element(times.begin(), times.end()) } } });
		json samplers = json::array(), channels = json::array();
		static const char* const kPaths[3] = { "translation", "rotation", "scale" };
		for (size_t n = 0; n < nodes.size(); ++n) {
			for (size_t p = 0; p < 3; ++p) {
				const Range& r = ranges[n * 3 + p];
				const size_t accessor = doc["accessors"].size();
				doc["accessors"].push_back({ { "bufferView", view }, { "byteOffset", r.offset }, { "componentType", 5126 },
					{ "count", count }, { "type", r.type } });
				channels.push_back({ { "sampler", samplers.size() },
					{ "target", { { "node", nodes[n].node }, { "path", kPaths[p] } } } });
				samplers.push_back({ { "input", input }, { "output", accessor }, { "interpolation", "LINEAR" } });
			}
		}
		doc["animations"] = json::array({ { { "name", "fx" }, { "samplers", samplers }, { "channels", channels } } });
	}

	const std::string text = doc.dump();
	out.clear();
	if (!file.binary) {
		out.assign(text.begin(), text.end());
		return true;
	}
	std::vector<uint8_t> jsonChunk(text.begin(), text.end());
	pad4(jsonChunk, ' ');
	pad4(file.bin);
	const size_t total = 12 + 8 + jsonChunk.size() + (file.hasBin || !file.bin.empty() ? 8 + file.bin.size() : 0);
	putU32(out, kGlbMagic);
	putU32(out, 2);
	putU32(out, uint32_t(total));
	putU32(out, uint32_t(jsonChunk.size()));
	putU32(out, kGlbJson);
	out.insert(out.end(), jsonChunk.begin(), jsonChunk.end());
	if (file.hasBin || !file.bin.empty()) {
		putU32(out, uint32_t(file.bin.size()));
		putU32(out, kGlbBin);
		out.insert(out.end(), file.bin.begin(), file.bin.end());
	}
	return true;
}

namespace {

// ---- particles: what the player draws, frame by frame ---------------------------

struct Sample {
	uint32_t id = 0;
	glm::vec4 posSize{ 0.f };
	glm::vec4 color{ 0.f };	///< with the track's tint and envelope
	glm::vec4 turn{ 0.f };		///< sprites: velocity and degrees; mesh particles: a quaternion
	float tile = 0.f;
	float erosion = 0.f;
};

struct Frame {
	std::vector<Sample> particles;
	glm::vec3 up{ 0.f, 1.f, 0.f };
};

/// One particle from the frame it appears to the frame it is last seen.
struct Life {
	int start = 0;
	std::vector<Sample> samples;
	int end() const { return start + int(samples.size()); }	///< one past the last frame
};

/// The lives in frames [from, to), in the order they start.
std::vector<Life> livesOf(const std::vector<Frame>& frames, int from, int to)
{
	std::vector<Life> lives;
	std::unordered_map<uint32_t, size_t> open, next;	// id -> its life, for particles in the last frame
	for (int f = from; f < to && f < int(frames.size()); ++f) {
		next.clear();
		for (const Sample& s : frames[size_t(f)].particles) {
			if (next.count(s.id)) continue;	// the same id twice in a frame: keep the first
			size_t life;
			if (auto it = open.find(s.id); it != open.end()) {
				life = it->second;
			} else {
				life = lives.size();
				lives.push_back({ f, {} });
			}
			lives[life].samples.push_back(s);
			next[s.id] = life;
		}
		open.swap(next);
	}
	return lives;
}

/// A run of consecutive rows one slot holds: a life, or the part of a life
/// that falls in one pass of a loop.
struct Segment {
	int row = 0;
	const Sample* first = nullptr;
	int count = 0;
	float state = 1.f;	///< 1 + how many times the life has wrapped round the loop
};

struct Cell {
	int row = 0, slot = 0;
	Sample sample;
	float state = 1.f;
};

struct ClipData {
	int rows = 0;
	std::vector<glm::vec3> ups;	///< one per row
	std::vector<Cell> cells;
	int slots = 0;
};

/// Gives every segment a slot. A slot stays empty for a row between two
/// occupants, so the shader never blends one particle into another.
void place(ClipData& clip, std::vector<Segment> segments)
{
	std::stable_sort(segments.begin(), segments.end(), [](const Segment& a, const Segment& b) { return a.row < b.row; });
	std::vector<int> freeFrom;	// per slot: the first row a new occupant may take
	for (const Segment& s : segments) {
		if (s.count <= 0) continue;
		int slot = -1;
		for (size_t i = 0; i < freeFrom.size(); ++i) {
			if (freeFrom[i] <= s.row) {
				slot = int(i);
				break;
			}
		}
		if (slot < 0) {
			slot = int(freeFrom.size());
			freeFrom.push_back(0);
		}
		freeFrom[size_t(slot)] = s.row + s.count + 1;
		for (int j = 0; j < s.count; ++j) clip.cells.push_back({ s.row + j, slot, s.first[j], s.state });
	}
	clip.slots = int(freeFrom.size());
}

ClipData straightClip(const std::vector<Frame>& frames, const std::vector<Life>& lives, int rows)
{
	ClipData clip;
	clip.rows = rows;
	std::vector<Segment> segments;
	for (const Life& l : lives)
		segments.push_back({ l.start, l.samples.data(), std::min(int(l.samples.size()), rows - l.start), 1.f });
	place(clip, std::move(segments));
	clip.ups.resize(size_t(rows), glm::vec3(0.f, 1.f, 0.f));
	for (int r = 0; r < rows && r < int(frames.size()); ++r) clip.ups[size_t(r)] = frames[size_t(r)].up;
	return clip;
}

/// One lap of a loop that repeats without a seam: the particles born in
/// frames [first, first + length), each followed until it dies and wrapped
/// back to the start as often as it takes. Row `length` repeats what row 0 of
/// the next pass holds, so a particle crossing the seam has a frame to blend
/// towards.
ClipData loopClip(const std::vector<Frame>& frames, const std::vector<Life>& lives, int first, int length)
{
	ClipData clip;
	clip.rows = length + 1;
	std::vector<Segment> segments;
	for (const Life& l : lives) {
		if (l.start < first || l.start >= first + length) continue;
		const int rel = l.start - first;
		const int n = int(l.samples.size());
		for (int k = 0; k * length < rel + n; ++k) {
			const int from = std::max(rel, k * length);			// in frames from `first`
			const int to = std::min(rel + n, (k + 1) * length + 1);	// one past, the seam's row included
			if (to <= from) continue;
			segments.push_back({ from - k * length, l.samples.data() + (from - rel), to - from, float(k + 1) });
		}
	}
	place(clip, std::move(segments));
	clip.ups.resize(size_t(clip.rows), glm::vec3(0.f, 1.f, 0.f));
	for (int r = 0; r < clip.rows; ++r)
		if (first + r < int(frames.size())) clip.ups[size_t(r)] = frames[size_t(first + r)].up;
	return clip;
}

struct ClipRef {
	int row = 0;	///< its first row in the track's texture, in frames
	int frames = 0;	///< how many frames a pass plays
	int rows = 0;	///< rows stored
	bool used = false;
};

json clipJson(const ClipRef& c) { return { { "row", c.row }, { "frames", c.frames }, { "rows", c.rows } }; }

struct ParticleTrackOut {
	const Track* track = nullptr;
	int index = 0;
	EmitterParams look;
	std::string texture;
	float stretch = 0.f;
	bool live = false;	///< simulated as it plays (not a cache)
	std::shared_ptr<const Model> mesh;
	std::vector<Frame> frames;	///< the recording being made

	std::vector<ClipData> clips;
	std::vector<ClipRef> refs;	///< in step with `clips`
	ClipRef linear;
	struct RegionClips {
		ClipRef intro, loop;
	};
	std::vector<RegionClips> regions;
	int rows = 0;

	ClipRef add(ClipData clip, int frames)
	{
		ClipRef ref{ rows, frames, clip.rows, true };
		rows += clip.rows;
		clips.push_back(std::move(clip));
		refs.push_back(ref);
		return ref;
	}
};

void capture(const RenderList& list, std::vector<ParticleTrackOut>& tracks, bool liveOnly)
{
	for (ParticleTrackOut& t : tracks) {
		if (liveOnly && !t.live) continue;
		const glm::vec3 up = t.frames.empty() ? glm::vec3(0.f, 1.f, 0.f) : t.frames.back().up;
		t.frames.emplace_back();
		t.frames.back().up = up;
	}
	for (const ParticleBatch& b : list.batches) {
		ParticleTrackOut* t = nullptr;
		for (ParticleTrackOut& candidate : tracks)
			if (candidate.track->id == b.trackId) t = &candidate;
		if (!t || (liveOnly && !t->live) || b.first + b.count > list.particles.size()) continue;
		Frame& f = t->frames.back();
		if (f.particles.empty()) f.up = b.up;
		for (size_t i = b.first; i < b.first + b.count; ++i) {
			const ParticleVisual& v = list.particles[i];
			Sample s;
			s.id = v.id;
			s.posSize = glm::vec4(v.pos, v.size);
			s.color = v.color * b.tint;
			if (t->mesh) {
				const glm::quat q = meshParticleRotation(b.orient, v.vel, v.rotation, v.id, b.up);
				s.turn = glm::vec4(q.x, q.y, q.z, q.w);
			} else {
				s.turn = glm::vec4(v.vel, v.rotation);
			}
			s.tile = v.frame;
			s.erosion = v.erosion;
			f.particles.push_back(s);
		}
	}
}

// ---- ribbons: the points of their paths, frame by frame -------------------------

/// One ribbon in one frame, head first.
struct Strip {
	uint32_t id = 0;
	int lap = 0;	///< 1 = drawn by the lap a loop crossfade brings in
	int born = 0;	///< the first frame after its path began
	std::vector<ParticleVisual> points;
};

using StripFrame = std::vector<Strip>;

struct RibbonTrackOut {
	const Track* track = nullptr;	///< as authored
	bool follows = false;			///< behind the particles of another track
	float span = 0.f;				///< seconds of path the recording holds
	std::vector<StripFrame> frames;	///< the recording being made

	std::vector<StripFrame> rows;	///< of all clips
	ClipRef linear, laps;
	struct RegionClips {
		ClipRef intro, loop;
	};
	std::vector<RegionClips> regions;

	ClipRef add(std::vector<StripFrame> clip)
	{
		const int n = int(clip.size());
		ClipRef ref{ int(rows.size()), n, n, true };
		rows.insert(rows.end(), std::make_move_iterator(clip.begin()), std::make_move_iterator(clip.end()));
		return ref;
	}
};

/// Leaves a ribbon's path as it is and takes out all that is worked out from
/// it: the width, the curves and the texture's place follow the point's age,
/// which moves on between two frames, so the shader does them. What the
/// player then draws carries the raw numbers: the size is what the path adds
/// to the width, the rotation the metres from the head, the erosion the age
/// over the span.
void recordPath(RibbonTrackData& r, float frame)
{
	// a frame more than is drawn, for the end to move along
	r.trail += frame;
	r.width = 1.f;
	r.widthOverTrail = FloatCurve(1.f);
	r.colorOverTrail = ColorCurve(glm::vec4(1.f));
	r.erosionOverTrail = FloatCurve(0.f);
	r.erosionOverTrail.keys = { { 0.f, 0.f }, { 1.f, 1.f } };
	r.mapping = RibbonMapping::Metres;
	r.tiling = 1.f;
	r.scroll = FloatCurve(0.f);
}

void captureRibbons(const RenderList& list, const EffectPlayer& player, float fps, std::vector<RibbonTrackOut>& tracks)
{
	for (RibbonTrackOut& t : tracks) {
		const int now = int(t.frames.size());
		StripFrame& frame = t.frames.emplace_back();
		// the lap that ends comes first; on its own, it is whichever has the clip in it
		int lap = t.follows || t.track->contains(player.time()) ? 0 : 1;
		for (const ParticleBatch& b : list.batches) {
			if (!b.ribbon || b.trackId != t.track->id || b.first + b.count > list.particles.size()) continue;
			bool head = true;
			for (size_t i = b.first; i < b.first + b.count; ++i) {
				const ParticleVisual& v = list.particles[i];
				if (head) frame.push_back({ v.id, lap, now, {} });
				Strip& strip = frame.back();
				strip.points.push_back(v);
				head = v.frame > 0.5f;
				if (head) strip.born = now - int(std::floor(v.erosion * t.span * fps + 1e-3f));
			}
			if (!t.follows) lap = 1;
		}
	}
}

/// A lap's ribbons behind particles, matched to the particles' own clips: up
/// to frame `first` everything as it played, and from there those born in
/// [first, first + length) again every lap. Gives the frames until that
/// repeats (`intro`) and one lap of it.
void loopFollowers(const std::vector<StripFrame>& frames, int first, int length, std::vector<StripFrame>& intro,
	std::vector<StripFrame>& loop)
{
	struct Seen {
		int born = 0;
		std::vector<std::pair<int, const Strip*>> at;
	};
	std::vector<Seen> seen;
	std::unordered_map<uint32_t, size_t> open;
	for (int f = 0; f < int(frames.size()); ++f) {
		for (const Strip& s : frames[size_t(f)]) {
			auto it = open.find(s.id);
			if (it == open.end()) {
				it = open.emplace(s.id, seen.size()).first;
				seen.push_back({ s.born, {} });
			}
			seen[it->second].at.push_back({ f, &s });
		}
	}
	int steady = first;
	for (const Seen& s : seen)
		if (s.born < first + length) steady = std::max(steady, s.at.back().first + 1);
	std::vector<StripFrame> rows(size_t(steady + length));
	for (const Seen& s : seen) {
		if (s.born >= first + length) continue;
		for (const auto& [f, strip] : s.at) {
			for (int at = f; at < int(rows.size()); at += length) {
				rows[size_t(at)].push_back(*strip);
				if (s.born < first) break;
			}
		}
	}
	intro.assign(rows.begin(), rows.begin() + steady);
	loop.assign(rows.begin() + steady, rows.end());
}

// ---- parameters: what a game can still set -----------------------------------

/// The part of a track the addon works out as it plays, so that a parameter
/// can act on it; null when the property is baked in.
const char* liveSlot(const Effect& effect, const Track& t, const std::string& property)
{
	const TrackType type = t.type();
	const bool particles = type == TrackType::Particles;
	const auto* ribbon = t.as<RibbonTrackData>();
	if (property == "track.tint")
		return particles || type == TrackType::BakedParticles || type == TrackType::Mesh || type == TrackType::Decal || ribbon
			|| type == TrackType::Light ? "tint" : nullptr;
	// where a scaled emitter's particles go is baked, and so is a trail behind them
	if (property == "track.scale")
		return type == TrackType::Mesh || type == TrackType::Decal || type == TrackType::Light || (ribbon && ribbon->source.empty())
			? "scale" : nullptr;
	if (property == "emitter.sizeOverLife") {
		for (const Track& other : effect.tracks)
			if (const auto* r = other.as<RibbonTrackData>(); r && r->particleSize && r->source == t.name) return nullptr;
		return "size";
	}
	if (property == "emitter.emissive" || property == "mesh.emissive") return "emissive";
	if (property == "ribbon.width") return "width";
	if (property == "light.intensity") return "intensity";
	if (property == "light.range") return "range";
	if (property == "sound.volume") return "volume";
	return nullptr;
}

struct LiveParameters {
	json list = json::array();
	std::map<std::pair<uint32_t, std::string>, float> most;	///< track and slot -> the most they make of it

	/// The most a slot can come to, for the bounds.
	float reach(uint32_t track, const char* slot, float otherwise = 1.f) const
	{
		const auto it = most.find({ track, slot });
		return it == most.end() ? otherwise : it->second;
	}
};

/// Puts the parameters' saved values into the tracks, except where the addon
/// applies them: there the track keeps what the parameter acts on. A link
/// that stays as saved is warned about.
LiveParameters takeOutParameters(Effect& effect, std::vector<std::string>& warnings)
{
	struct Use {
		const char* slot = nullptr;
		bool replaces = false, adds = false;
	};
	std::map<std::pair<uint32_t, std::string>, Use> uses;
	Property p;
	for (const Parameter& parameter : effect.parameters)
		for (const ParameterLink& l : parameter.links) {
			const Track* t = effect.find(l.track);
			if (!t || !effect.audible(*t) || !findLinked(effect, parameter, l, p)) continue;
			Use& use = uses[{ l.track, l.property }];
			use.slot = liveSlot(effect, *t, l.property);
			use.replaces = use.replaces || l.mode == LinkMode::Replace;
			use.adds = use.adds || l.mode == LinkMode::Add;
		}
	for (auto& [where, use] : uses) {
		if (!use.slot) continue;
		// These the addon has as one number. The rest is a curve in the
		// samples, which it can only multiply, or do without.
		const std::string slot = use.slot;
		if (slot == "width" || slot == "emissive") continue;
		if (use.adds || (slot == "scale" && use.replaces)) use.slot = nullptr;
	}

	LiveParameters live;
	Effect fixed = effect;
	for (size_t i = 0; i < effect.parameters.size(); ++i) {
		const Parameter& parameter = effect.parameters[i];
		const bool color = parameter.kind == ParameterKind::Color;
		json links = json::array();
		std::vector<ParameterLink>& left = fixed.parameters[i].links;
		left.clear();
		std::string stays;
		for (const ParameterLink& l : parameter.links) {
			const auto it = uses.find({ l.track, l.property });
			if (it == uses.end()) continue;
			if (!it->second.slot) {
				left.push_back(l);
				stays += (stays.empty() ? "" : ", ") + effect.find(l.track)->name + "'s " + l.property;
				continue;
			}
			json link = { { "track", l.track }, { "slot", it->second.slot }, { "mode", toString(l.mode) } };
			if (!color) {
				link["from"] = finiteOr0(l.from);
				link["to"] = finiteOr0(l.to);
				const auto* ribbon = effect.find(l.track)->as<RibbonTrackData>();
				const float authored = l.property == "ribbon.width" && ribbon ? ribbon->width : 1.f;
				float& most = live.most.emplace(std::pair(l.track, std::string(it->second.slot)), authored).first->second;
				const float by = std::max({ finiteOr0(l.from), finiteOr0(l.to), 0.f });
				most = l.mode == LinkMode::Replace ? by : l.mode == LinkMode::Add ? most + by : most * by;
			}
			links.push_back(std::move(link));
		}
		if (!stays.empty()) warnings.push_back("parameter " + parameter.name + ": baked at its saved value for " + stays);
		if (links.empty()) continue;
		json j = { { "name", parameter.name }, { "type", toString(parameter.kind) }, { "links", links } };
		if (color) {
			j["color"] = { finiteOr0(parameter.color.r), finiteOr0(parameter.color.g), finiteOr0(parameter.color.b) };
		} else {
			j["value"] = finiteOr0(parameter.value);
			j["min"] = finiteOr0(parameter.min);
			j["max"] = finiteOr0(parameter.max);
		}
		live.list.push_back(std::move(j));
	}
	applyParameters(fixed);
	effect = std::move(fixed);
	effect.parameters.clear();

	// What a parameter replaces is 1 in the samples, for it to multiply.
	for (const auto& [where, use] : uses) {
		Track* t = effect.find(where.first);
		if (!use.slot || !use.replaces || !t) continue;
		const std::string slot = use.slot;
		if (slot == "tint") {
			auto white = [](glm::vec4& c) { c = glm::vec4(1.f, 1.f, 1.f, c.a); };
			white(t->tint.constant);
			for (Key<glm::vec4>& k : t->tint.keys) white(k.value);
		} else if (slot == "size") {
			t->as<ParticleTrackData>()->emitter.sizeOverLife = FloatCurve(1.f);
		} else if (slot == "intensity") {
			t->as<LightTrackData>()->intensity = FloatCurve(1.f);
		} else if (slot == "range") {
			t->as<LightTrackData>()->range = FloatCurve(1.f);
		} else if (slot == "volume") {
			t->as<SoundTrackData>()->volume = FloatCurve(1.f);
		}
	}
	return live;
}

/// A part of the timeline that goes round: a looping stage, or the whole of a
/// looping effect with a crossfade.
struct Region {
	int stage = -1;	///< -1 = the effect
	float start = 0.f, end = 0.f, crossfade = 0.f;
	float period = 0.f;	///< seconds a lap takes: the length less the crossfade
	int loopFrames = 1;	///< frames in a lap
	int loopFirst = 0;	///< the frame, from the loop's start, the kept lap begins at
};

void putTexel(std::vector<uint8_t>& out, size_t texel, const glm::vec4& v, bool full)
{
	if (full) {
		const float f[4] = { finiteOr0(v.x), finiteOr0(v.y), finiteOr0(v.z), finiteOr0(v.w) };
		std::memcpy(out.data() + texel * 16, f, 16);
		return;
	}
	uint16_t h[4];
	for (int i = 0; i < 4; ++i) h[i] = glm::packHalf1x16(std::clamp(finiteOr0(v[i]), -65504.f, 65504.f));
	std::memcpy(out.data() + texel * 8, h, 8);
}

struct FileSet {
	std::vector<GodotExportFile>& files;
	std::map<std::string, std::string> keys;	///< name -> what it holds

	/// Adds a file under `wanted`, or under a numbered name when another
	/// file already has it. The same content under the same name is added once.
	std::string add(const std::string& wanted, const std::string& key, const std::string& source, std::vector<uint8_t> bytes = {})
	{
		std::string name = wanted;
		for (int n = 2;; ++n) {
			auto it = keys.find(name);
			if (it == keys.end()) break;
			if (it->second == key) return name;
			const fs::path p(wanted);
			name = (p.parent_path() / (p.stem().string() + "_" + std::to_string(n) + p.extension().string())).generic_string();
		}
		keys[name] = key;
		files.push_back({ name, source, std::move(bytes) });
		return name;
	}
};

/// Whether a .gltf may take `uri` along as a file beside it: a plain name (no
/// folder, no way up or out of the model's own folder) of a buffer or a
/// picture. An effect file can come from anywhere, and what the export copies
/// ends up in a game's project, so a model must not be able to name some
/// other file of the machine's.
bool isSideFile(const std::string& uri)
{
	const fs::path rel(uri);
	if (rel.has_root_path() || rel.has_parent_path() || uri.find("..") != std::string::npos) return false;
	if (safeFileName(uri) != uri) return false;
	const std::string ext = lowerExtension(uri);
	return ext == ".bin" || ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" || ext == ".ktx2";
}

/// Adds the buffers and pictures a .gltf names beside it; .glb files have none.
void addSideFiles(FileSet& files, const std::string& modelPath, const json& doc, std::vector<std::string>& warnings)
{
	for (const std::string& uri : gltfSideFiles(doc)) {
		if (!isSideFile(uri)) {
			warnings.push_back(safeFileName(modelPath) + " names " + uri
				+ ", which is not a buffer or picture beside it: not copied");
			continue;
		}
		const fs::path folder = fs::path(modelPath).parent_path();
		const std::string side = (folder / uri).string();
		// a link beside the model may still lead out of its folder
		std::error_code ec1, ec2;
		const fs::path real = fs::weakly_canonical(side, ec1);
		const fs::path realFolder = fs::weakly_canonical(folder.empty() ? fs::path(".") : folder, ec2);
		if (ec1 || ec2 || real.parent_path() != realFolder) {
			warnings.push_back(safeFileName(modelPath) + ": " + uri + " is not a file in the model's own folder: not copied");
			continue;
		}
		files.add("models/" + uri, "copy:" + side, side);
	}
}

/// Copies a model as it is, with the files a .gltf names beside it.
std::string addModelCopy(FileSet& files, const std::string& path, std::vector<std::string>& warnings)
{
	const std::string name = files.add("models/" + safeFileName(path), "copy:" + path, path);
	GltfFile gltf;
	std::string error;
	if (readGltf(path, gltf, error)) addSideFiles(files, path, gltf.doc, warnings);
	return name;
}

/// Whether a file starts as a sound Godot imports does: WAV, Ogg or MP3. The
/// name alone is not trusted: a sound track's file is copied into the game's
/// project, and an effect from elsewhere could name any file as its sound.
bool isSoundFile(const std::string& path)
{
	const std::string ext = lowerExtension(path);
	if (ext != ".wav" && ext != ".ogg" && ext != ".mp3") return false;
	unsigned char h[12] = {};
	std::ifstream in(path, std::ios::binary);
	in.read(reinterpret_cast<char*>(h), sizeof h);
	if (in.gcount() < 12) return false;
	if (ext == ".wav") return std::memcmp(h, "RIFF", 4) == 0 && std::memcmp(h + 8, "WAVE", 4) == 0;
	if (ext == ".ogg") return std::memcmp(h, "OggS", 4) == 0;
	return std::memcmp(h, "ID3", 3) == 0 || (h[0] == 0xFF && (h[1] & 0xE0) == 0xE0);	// a tag, or a frame's sync bits
}

} // namespace

std::string godotBundleName(const std::string& from)
{
	std::string out;
	for (char c : fs::path(from).filename().string()) {
		if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') out += c;
		else if (c == '.' || c == ' ') out += '_';
	}
	return out.empty() ? "effect" : out;
}

bool bakeForGodot(const Effect& source, AssetCache& assets, const std::string& name, const GodotExportOptions& options,
	GodotBundle& out, std::string& error)
{
	out = GodotBundle();
	Effect effect = source;
	const LiveParameters live = takeOutParameters(effect, out.warnings);
	if (effect.glow.on()) out.warnings.push_back("glow is left out: in Godot it belongs to the scene, in its Environment");
	const float fps = options.fps;
	if (!(fps >= 1.f && fps <= 240.f)) {
		error = "fps must be between 1 and 240";
		return false;
	}
	const float duration = std::max(0.f, effect.duration);
	const float dt = 1.f / fps;
	FileSet files{ out.files, {} };
	json tracksJson = json::array();
	glm::vec3 boundsMin(1e30f), boundsMax(-1e30f);
	auto grow = [&](const glm::vec3& lo, const glm::vec3& hi) {
		boundsMin = glm::min(boundsMin, lo);
		boundsMax = glm::max(boundsMax, hi);
	};

	// ---- the loops ----
	std::vector<Region> regions;
	for (size_t i = 0; i < effect.stages.size(); ++i) {
		const float start = effect.stages[i].start, end = effect.stageEnd(int(i));
		if (!effect.stages[i].loop || end - start <= 1e-3f) continue;
		regions.push_back({ int(i), start, end, effect.stageCrossfade(int(i)) });
	}
	if (regions.empty() && effect.loop && effect.effectCrossfade() > 0.f && duration > 1e-3f)
		regions.push_back({ -1, 0.f, duration, effect.effectCrossfade() });
	for (Region& r : regions) {
		r.period = std::max(dt, r.end - r.start - r.crossfade);
		r.loopFrames = std::max(1, int(std::lround(r.period * fps)));
		r.loopFirst = int(std::ceil(r.period * fps - 1e-3f));
	}

	// ---- particle tracks ----
	std::vector<ParticleTrackOut> particles;
	for (size_t i = 0; i < effect.tracks.size(); ++i) {
		const Track& t = effect.tracks[i];
		if (!effect.audible(t)) continue;
		ParticleTrackOut p;
		p.track = &t;
		p.index = int(i);
		if (const auto* live = t.as<ParticleTrackData>()) {
			p.look = live->emitter;
			p.texture = live->emitter.texture;
			p.stretch = live->emitter.stretch;
			p.live = true;
		} else if (const auto* baked = t.as<BakedParticleTrackData>()) {
			p.look = baked->source;
			p.texture = baked->texture;
			p.stretch = baked->stretch;
		} else {
			continue;
		}
		if (!p.look.mesh.empty()) {
			std::string why;
			p.mesh = assets.model(p.look.mesh, &why);
			if (!p.mesh) out.warnings.push_back(t.name + ": " + why + "; drawn as sprites");
		}
		p.regions.resize(regions.size());
		particles.push_back(std::move(p));
	}

	// ---- ribbon tracks ----
	Effect recorded = effect;
	std::vector<RibbonTrackOut> ribbons;
	for (size_t i = 0; i < effect.tracks.size(); ++i) {
		const Track& t = effect.tracks[i];
		const auto* r = t.as<RibbonTrackData>();
		if (!r || !effect.audible(t)) continue;
		RibbonTrackOut o;
		o.track = &t;
		o.follows = !r->source.empty();
		o.span = r->trail + dt;
		o.regions.resize(regions.size());
		recordPath(*recorded.tracks[i].as<RibbonTrackData>(), dt);
		ribbons.push_back(std::move(o));
	}

	RenderList list;
	// The timeline played straight through.
	const int linearFrames = int(std::floor(duration * fps + 1e-4f)) + 1;
	{
		EffectPlayer player;
		player.bind(&recorded, &assets);
		for (int i = 0; i < linearFrames; ++i) {
			player.seek(std::min(float(i) * dt, duration));
			list.clear();
			player.collect(list);
			capture(list, particles, false);
			captureRibbons(list, player, fps, ribbons);
		}
		for (const auto& [id, why] : player.problems()) {
			const Track* t = effect.find(id);
			out.warnings.push_back((t ? t->name : std::string("track")) + ": " + why);
		}
		for (ParticleTrackOut& p : particles) {
			p.linear = p.add(straightClip(p.frames, livesOf(p.frames, 0, linearFrames), linearFrames), linearFrames);
			p.frames.clear();
		}
		for (RibbonTrackOut& r : ribbons) {
			r.linear = r.add(std::move(r.frames));
			r.frames.clear();
		}
	}
	// A loop with no crossfade starts over, but a ribbon drawn across its end
	// still has the lap before behind it.
	if (effect.loop && regions.empty() && duration > 1e-3f) {
		const float end = duration - 1e-4f;	// short of going round
		for (RibbonTrackOut& r : ribbons) {
			if (r.follows || r.track->end < duration - 1e-3f || r.track->start >= r.span) continue;
			EffectPlayer player;
			player.bind(&recorded, &assets);
			player.play();
			for (int lap = 0; lap < int(std::ceil(r.span / duration)); ++lap) player.advance(duration);
			if (player.time() > duration * 0.5f) player.advance(duration - player.time() + 1e-5f);
			std::vector<RibbonTrackOut> one(1);
			one[0].track = r.track;
			one[0].span = r.span;
			for (int i = 0; i < linearFrames; ++i) {
				if (i > 0) player.advance(std::min(float(i) * dt, end) - player.time());
				list.clear();
				player.collect(list);
				captureRibbons(list, player, fps, one);
			}
			r.laps = r.add(std::move(one[0].frames));
		}
	}
	// Each loop, as the player goes round it.
	for (size_t ri = 0; ri < regions.size(); ++ri) {
		const Region& r = regions[ri];
		const int windowEnd = r.loopFirst + r.loopFrames;
		const int cap = windowEnd + std::max(1, int(options.maxLoopTail * fps));
		// A path repeats once all of it that shows was made in full laps.
		auto pathRepeats = [&](const RibbonTrackOut& t) { return r.loopFirst + int(std::ceil(t.span * fps)); };
		int pathsEnd = windowEnd;
		for (const RibbonTrackOut& t : ribbons)
			if (!t.follows) pathsEnd = std::max(pathsEnd, pathRepeats(t) + r.loopFrames);
		EffectPlayer player;
		player.bind(&recorded, &assets);
		player.seek(r.start);
		player.play();
		std::vector<std::unordered_map<uint32_t, int>> born(particles.size());	// id -> the frame it appeared
		bool capped = false;
		for (int i = 0;; ++i) {
			if (i > 0) player.advance(dt);
			list.clear();
			player.collect(list);
			capture(list, particles, true);
			captureRibbons(list, player, fps, ribbons);
			// Go on until everything born up to the kept lap's end is gone.
			bool waiting = false;
			for (size_t pi = 0; pi < particles.size(); ++pi) {
				if (!particles[pi].live) continue;
				for (const Sample& s : particles[pi].frames.back().particles) {
					const int at = born[pi].emplace(s.id, i).first->second;
					waiting = waiting || at < windowEnd;
				}
			}
			for (const RibbonTrackOut& t : ribbons)
				if (t.follows)
					for (const Strip& strip : t.frames.back()) waiting = waiting || strip.born < windowEnd;
			if (i >= pathsEnd && !waiting) break;
			if (i >= std::max(cap, pathsEnd)) {
				capped = true;
				break;
			}
		}
		if (capped)
			out.warnings.push_back("a loop from " + std::to_string(r.start) + " s has particles that outlive "
				+ std::to_string(options.maxLoopTail) + " s: they are cut short");
		for (ParticleTrackOut& p : particles) {
			if (!p.live) continue;
			const int recorded = int(p.frames.size());
			const std::vector<Life> lives = livesOf(p.frames, 0, recorded);
			p.frames.resize(size_t(std::max(recorded, windowEnd + 1)));	// the seam's row may be past the end
			if (!lives.empty()) {
				// The first laps as they played, less what the kept lap takes over.
				std::vector<Life> before;
				int last = r.loopFirst;
				for (const Life& l : lives) {
					if (l.start >= r.loopFirst) continue;
					before.push_back(l);
					last = std::max(last, l.end());
				}
				const int introRows = last + 1;	// an empty row ends it
				p.regions[ri].intro = p.add(straightClip(p.frames, before, introRows), introRows);
				p.regions[ri].loop = p.add(loopClip(p.frames, lives, r.loopFirst, r.loopFrames), r.loopFrames);
			}
			p.frames.clear();
		}
		for (RibbonTrackOut& t : ribbons) {
			std::vector<StripFrame> intro, loop;
			if (t.follows) {
				loopFollowers(t.frames, r.loopFirst, r.loopFrames, intro, loop);
			} else {
				const auto from = t.frames.begin() + pathRepeats(t);
				loop.assign(from, from + r.loopFrames);
				intro.assign(t.frames.begin(), from);
			}
			t.regions[ri].intro = t.add(std::move(intro));
			t.regions[ri].loop = t.add(std::move(loop));
			t.frames.clear();
		}
	}

	// ---- the tracks, in the effect's order ----
	const size_t texelBytes = options.fullFloat ? 16 : 8;
	for (size_t i = 0; i < effect.tracks.size(); ++i) {
		const Track& t = effect.tracks[i];
		if (!effect.audible(t)) continue;
		json j = { { "index", i }, { "id", t.id }, { "name", t.name }, { "start", seconds(t.start) }, { "end", seconds(t.end) },
			{ "blend", toString(t.blend) } };

		if (t.type() == TrackType::Particles || t.type() == TrackType::BakedParticles) {
			ParticleTrackOut* p = nullptr;
			for (ParticleTrackOut& candidate : particles)
				if (candidate.track == &t) p = &candidate;
			if (!p) continue;
			int slots = 0;
			for (const ClipData& c : p->clips) slots = std::max(slots, c.slots);
			j["type"] = "particles";
			j["cache"] = !p->live;
			j["orient"] = toString(p->look.orient);
			j["shading"] = toString(p->look.shading);
			j["stretch"] = p->stretch;
			j["emissive"] = p->look.emissive;
			j["tiles"] = { std::clamp(p->look.tilesX, 1, 64), std::clamp(p->look.tilesY, 1, 64) };
			j["softEdge"] = p->look.softEdge;
			j["slots"] = slots;
			if (p->mesh) {
				j["mesh"] = addModelCopy(files, p->mesh->path, out.warnings);
			} else {
				std::string why;
				const auto image = assets.texture(p->texture, &why);
				if (image && image->width > 0 && image->height > 0) {
					const std::string key = isBuiltinParticleTexture(p->texture) ? "builtin:" + p->texture
																			 : "texture:" + assets.resolve(p->texture);
					const std::string file = "textures/" + slug(fs::path(p->texture).stem().string()) + ".png";
					j["texture"] = files.add(file, key, {}, encodePng(image->rgba, uint32_t(image->width), uint32_t(image->height)));
				} else {
					out.warnings.push_back(t.name + ": no texture " + p->texture + (why.empty() ? "" : " (" + why + ")"));
				}
			}
			if (slots > 0) {
				const int width = slots + 1, height = p->rows * 4;
				if (width > 16384 || height > 16384) {
					error = t.name + ": its particle data would need a " + std::to_string(width) + " x " + std::to_string(height)
						+ " texture; lower the fps or shorten the effect";
					return false;
				}
				if (width > 4096 || height > 4096)
					out.warnings.push_back(t.name + ": its particle data is a " + std::to_string(width) + " x "
						+ std::to_string(height) + " texture, more than some phones take");
				std::vector<uint8_t> texels(size_t(width) * size_t(height) * texelBytes, 0);
				glm::vec3 lo(1e30f), hi(-1e30f);
				for (size_t c = 0; c < p->clips.size(); ++c) {
					const ClipData& clip = p->clips[c];
					const int row0 = p->refs[c].row;
					for (int r = 0; r < clip.rows; ++r)
						putTexel(texels, size_t((row0 + r) * 4) * size_t(width), glm::vec4(clip.ups[size_t(r)], 0.f), options.fullFloat);
					for (const Cell& cell : clip.cells) {
						const size_t at = size_t((row0 + cell.row) * 4) * size_t(width) + size_t(cell.slot + 1);
						const Sample& s = cell.sample;
						putTexel(texels, at, s.posSize, options.fullFloat);
						putTexel(texels, at + size_t(width), s.color, options.fullFloat);
						putTexel(texels, at + size_t(width) * 2, s.turn, options.fullFloat);
						putTexel(texels, at + size_t(width) * 3,
							glm::vec4(s.tile, s.erosion, particleRandom(s.id), cell.state), options.fullFloat);
						const glm::vec3 pos(finiteOr0(s.posSize.x), finiteOr0(s.posSize.y), finiteOr0(s.posSize.z));
						const float reach = std::abs(finiteOr0(s.posSize.w)) * live.reach(t.id, "size") * (p->mesh ? 2.f : 1.f)
							* (1.f + std::max(0.f, p->stretch) * (p->mesh ? 0.f : glm::length(glm::vec3(s.turn))));
						lo = glm::min(lo, pos - reach);
						hi = glm::max(hi, pos + reach);
					}
				}
				if (p->mesh) {
					// a mesh particle reaches as far as its model does
					const float r = glm::length(glm::max(glm::abs(p->mesh->boundsMin), glm::abs(p->mesh->boundsMax)));
					const glm::vec3 centre = (lo + hi) * 0.5f, half = (hi - lo) * 0.5f * std::max(1.f, r);
					lo = centre - half;
					hi = centre + half;
				}
				grow(lo, hi);
				j["aabb"] = { lo.x, lo.y, lo.z, hi.x, hi.y, hi.z };
				const size_t offset = pad4(out.block);
				out.block.insert(out.block.end(), texels.begin(), texels.end());
				j["data"] = { { "offset", offset }, { "width", width }, { "height", height },
					{ "format", options.fullFloat ? "rgbaf" : "rgbah" } };
				j["linear"] = clipJson(p->linear);
				json rj = json::array();
				for (const auto& rc : p->regions) {
					if (rc.loop.used) rj.push_back({ { "intro", clipJson(rc.intro) }, { "loop", clipJson(rc.loop) } });
					else rj.push_back(nullptr);
				}
				j["regions"] = rj;
			}
			tracksJson.push_back(std::move(j));
		} else if (const auto* m = t.as<MeshTrackData>()) {
			std::string why;
			const auto model = assets.model(m->model, &why);
			if (!model) {
				out.warnings.push_back(t.name + ": " + (m->model.empty() ? "no model" : why));
				continue;
			}
			const float length = std::max(0.f, t.length());
			const int frames = int(std::ceil(length * fps - 1e-4f)) + 1;
			std::vector<float> times(static_cast<size_t>(frames));
			for (int f = 0; f < frames; ++f) times[size_t(f)] = std::min(float(f) * dt, length);

			// The clips, as the player blends them.
			int a = -1;
			if (m->clipA.empty()) a = model->animations.empty() ? -1 : 0;
			else if (m->clipA != "-") a = model->findAnimation(m->clipA);
			const int b = m->clipB.empty() || m->clipB == "-" ? -1 : model->findAnimation(m->clipB);
			std::set<int> moving;
			for (int clip : { a, b }) {
				if (clip < 0) continue;
				for (const AnimChannel& ch : model->animations[size_t(clip)].channels)
					if (ch.node >= 0 && size_t(ch.node) < model->nodes.size()) moving.insert(ch.node);
			}
			std::vector<GltfBakedNode> baked;
			for (int node : moving) baked.push_back({ node, {}, {}, {} });
			auto clipTime = [&](int clip, float local) {
				const float dur = model->animations[size_t(clip)].duration;
				float at = m->clipOffset + m->speed.integral(local);
				// a damaged file's numbers can overflow: sample() needs a real time
				if (dur <= 0.f || !std::isfinite(at)) return 0.f;
				if (m->loop) {
					at = std::fmod(at, dur);
					if (at < 0.f) at += dur;
				} else {
					at = std::clamp(at, 0.f, dur);
				}
				return at;
			};
			std::vector<NodePose> pose, poseB;
			std::vector<float> samples;	// position, rotation (xyzw), scale, tint
			glm::quat lastTurn(1.f, 0.f, 0.f, 0.f);
			glm::vec3 lo(1e30f), hi(-1e30f);
			for (int f = 0; f < frames; ++f) {
				const float local = times[size_t(f)];
				if (!baked.empty()) {
					pose = model->restPose();
					if (a >= 0) model->sample(a, clipTime(a, local), pose);
					const float w = std::clamp(m->clipBlend.eval(local), 0.f, 1.f);
					if (b >= 0 && w > 0.f) {
						poseB = model->restPose();
						model->sample(b, clipTime(b, local), poseB);
						Model::blend(pose, poseB, w);
					}
					for (GltfBakedNode& n : baked) {
						const NodePose& np = pose[size_t(n.node)];
						glm::vec4 q(np.r.x, np.r.y, np.r.z, np.r.w);
						if (!n.rotation.empty() && glm::dot(n.rotation.back(), q) < 0.f) q = -q;
						n.translation.push_back(np.t);
						n.rotation.push_back(q);
						n.scale.push_back(np.s);
					}
				}
				const glm::vec3 pos = t.transform.position.eval(local);
				const glm::vec3 r = glm::radians(t.transform.rotation.eval(local));
				const glm::vec3 scale = t.transform.scale.eval(local);
				glm::quat turn = glm::quat_cast(glm::mat3(glm::eulerAngleYXZ(r.y, r.x, r.z)));
				if (glm::dot(turn, lastTurn) < 0.f) turn = -turn;
				lastTurn = turn;
				glm::vec4 tint = t.tint.eval(local);
				tint.a *= t.envelope(local);
				for (float v : { pos.x, pos.y, pos.z, turn.x, turn.y, turn.z, turn.w, scale.x, scale.y, scale.z, tint.r, tint.g,
						 tint.b, tint.a })
					samples.push_back(finiteOr0(v));
				// Bounds: the model's box, moved by the track; half as much
				// again for what an animation adds.
				const glm::mat4 xform = t.transform.eval(local) * glm::scale(glm::mat4(1.f), glm::vec3(std::max(1.f, live.reach(t.id, "scale"))));
				const glm::vec3 c = (model->boundsMin + model->boundsMax) * 0.5f, h = (model->boundsMax - model->boundsMin) * 0.75f;
				for (int corner = 0; corner < 8; ++corner) {
					const glm::vec3 p = c + h * glm::vec3(corner & 1 ? 1.f : -1.f, corner & 2 ? 1.f : -1.f, corner & 4 ? 1.f : -1.f);
					const glm::vec3 w = glm::vec3(xform * glm::vec4(p, 1.f));
					lo = glm::min(lo, w);
					hi = glm::max(hi, w);
				}
			}
			grow(lo, hi);

			j["type"] = "mesh";
			if (baked.empty()) {
				j["scene"] = addModelCopy(files, model->path, out.warnings);
				j["clip"] = "";
			} else {
				std::vector<uint8_t> bytes;
				bool binary = false;
				if (!rewriteGltfAnimation(model->path, times, baked, bytes, binary, why)) {
					out.warnings.push_back(t.name + ": " + why);
					continue;
				}
				const std::string file = "models/" + slug(name) + "_" + slug(t.name) + "_" + std::to_string(t.id)
					+ (binary ? ".glb" : ".gltf");
				j["scene"] = files.add(file, "baked:" + file, {}, std::move(bytes));
				j["clip"] = "fx";
				// a .gltf still names its buffers and images beside it
				GltfFile source;
				if (!binary && readGltf(model->path, source, why)) addSideFiles(files, model->path, source.doc, out.warnings);
			}
			j["unlit"] = m->unlit;
			j["emissive"] = m->emissive;
			j["glass"] = std::isnan(m->glass) ? 0.f : std::clamp(m->glass, 0.f, 1.f);
			j["frost"] = std::isnan(m->frost) ? 0.f : std::clamp(m->frost, 0.f, 1.f);
			j["aabb"] = { lo.x, lo.y, lo.z, hi.x, hi.y, hi.z };
			j["samples"] = { { "offset", appendFloats(out.block, samples) }, { "count", frames }, { "stride", 14 } };
			tracksJson.push_back(std::move(j));
		} else if (const auto* r = t.as<RibbonTrackData>()) {
			const auto it = std::find_if(ribbons.begin(), ribbons.end(), [&](const RibbonTrackOut& o) { return o.track == &t; });
			if (it == ribbons.end()) continue;
			const RibbonTrackOut& o = *it;
			std::string why;
			const auto image = assets.texture(r->texture, &why);
			if (!image || image->width <= 0 || image->height <= 0) {
				out.warnings.push_back(t.name + ": no texture " + r->texture + (why.empty() ? "" : " (" + why + ")"));
				continue;
			}
			// A row a frame: the points of its ribbons, one after the other.
			size_t most = 0;
			json counts = json::array();	// a row's points, of the lap that ends and of the one a crossfade brings in
			for (const StripFrame& row : o.rows) {
				size_t n[2] = { 0, 0 };
				for (const Strip& s : row) n[s.lap] += s.points.size();
				counts.push_back(n[0]);
				counts.push_back(n[1]);
				most = std::max(most, n[0] + n[1]);
			}
			if (most == 0) continue;	// never seen; the player's own warning says why, if there is one
			const size_t width = most + 1, height = o.rows.size() * 4;
			if (width > 16384 || height > 16384) {
				error = t.name + ": its paths would need a " + std::to_string(width) + " x " + std::to_string(height)
					+ " texture; lower the fps, or shorten the trail or the effect";
				return false;
			}
			if (width > 4096 || height > 4096)
				out.warnings.push_back(t.name + ": its paths are a " + std::to_string(width) + " x " + std::to_string(height)
					+ " texture, more than some phones take");
			float widest = 0.f;
			json curves = json::array();	// colour, width and erosion over the trail
			const int steps = 64;
			for (int k = 0; k < steps; ++k) {
				const float along = float(k) / float(steps - 1);
				const glm::vec4 c = r->colorOverTrail.eval(along);
				const float w = std::max(0.f, finiteOr0(r->widthOverTrail.eval(along)));
				widest = std::max(widest, w);
				for (float v : { c.r, c.g, c.b, c.a, w, std::clamp(finiteOr0(r->erosionOverTrail.eval(along)), 0.f, 1.f) })
					curves.push_back(finiteOr0(v));
			}
			const float half = 0.5f * widest * std::max(1.f, live.reach(t.id, "scale"))
				* std::max({ r->width, live.reach(t.id, "width", r->width), 0.f });
			std::vector<uint8_t> texels(width * height * texelBytes, 0);
			glm::vec3 lo(1e30f), hi(-1e30f);
			for (size_t row = 0; row < o.rows.size(); ++row) {
				size_t column = 1;
				for (const Strip& s : o.rows[row]) {
					float nth = 1.f;	// from the head; 0 is a texel with no point
					for (const ParticleVisual& v : s.points) {
						const size_t at = row * 4 * width + column++;
						putTexel(texels, at, glm::vec4(v.pos, v.size), options.fullFloat);
						putTexel(texels, at + width, v.color, options.fullFloat);
						putTexel(texels, at + width * 2, glm::vec4(v.vel, v.rotation), options.fullFloat);
						putTexel(texels, at + width * 3, glm::vec4(v.erosion, v.frame, float(s.lap), nth), options.fullFloat);
						nth += 1.f;
						const glm::vec3 pos(finiteOr0(v.pos.x), finiteOr0(v.pos.y), finiteOr0(v.pos.z));
						const float reach = half * std::abs(finiteOr0(v.size));
						lo = glm::min(lo, pos - reach);
						hi = glm::max(hi, pos + reach);
					}
				}
			}
			grow(lo, hi);

			const float length = std::max(0.f, t.length());
			const int frames = int(std::ceil(length * fps - 1e-4f)) + 1;
			std::vector<float> samples;	// tint, textures scrolled
			for (int f = 0; f < frames; ++f) {
				const float local = std::min(float(f) * dt, length);
				glm::vec4 tint = t.tint.eval(local);
				tint.a *= t.envelope(local);
				for (float v : { tint.r, tint.g, tint.b, tint.a, r->scroll.integral(local) }) samples.push_back(finiteOr0(v));
			}
			j["type"] = "ribbon";
			const std::string key = isBuiltinParticleTexture(r->texture) ? "builtin:" + r->texture : "texture:" + assets.resolve(r->texture);
			j["texture"] = files.add("textures/" + slug(fs::path(r->texture).stem().string()) + ".png", key, {},
				encodePng(image->rgba, uint32_t(image->width), uint32_t(image->height)));
			j["follows"] = o.follows;
			j["blade"] = r->facing == RibbonFacing::Blade && !o.follows;
			j["metres"] = r->mapping == RibbonMapping::Metres;
			j["tiling"] = r->tiling;
			j["trail"] = r->trail;
			j["span"] = o.span;
			j["width"] = r->width;
			j["softEdge"] = r->softEdge;
			j["curves"] = curves;
			j["points"] = most;
			j["counts"] = counts;
			j["aabb"] = { lo.x, lo.y, lo.z, hi.x, hi.y, hi.z };
			const size_t offset = pad4(out.block);
			out.block.insert(out.block.end(), texels.begin(), texels.end());
			j["data"] = { { "offset", offset }, { "width", width }, { "height", height },
				{ "format", options.fullFloat ? "rgbaf" : "rgbah" } };
			j["linear"] = clipJson(o.linear);
			if (o.laps.used) j["laps"] = clipJson(o.laps);
			json rj = json::array();
			for (const auto& rc : o.regions) rj.push_back({ { "intro", clipJson(rc.intro) }, { "loop", clipJson(rc.loop) } });
			j["regions"] = rj;
			j["samples"] = { { "offset", appendFloats(out.block, samples) }, { "count", frames }, { "stride", 5 } };
			tracksJson.push_back(std::move(j));
		} else if (const auto* l = t.as<LightTrackData>()) {
			const float length = std::max(0.f, t.length());
			const int frames = int(std::ceil(length * fps - 1e-4f)) + 1;
			std::vector<float> samples;	// position, where it shines, range, colour times brightness
			for (int f = 0; f < frames; ++f) {
				const float local = std::min(float(f) * dt, length);
				const glm::mat4 xform = t.transform.eval(local);
				const glm::vec3 pos(xform[3]), down = -glm::vec3(xform[1]);
				const float tall = glm::length(down);
				const glm::vec3 dir = tall > 1e-9f ? down / tall : glm::vec3(0.f, -1.f, 0.f);
				const float scale = std::max({ glm::length(glm::vec3(xform[0])), tall, glm::length(glm::vec3(xform[2])) });
				const glm::vec4 tint = t.tint.eval(local);
				const glm::vec3 color = glm::vec3(tint) * (std::max(0.f, l->intensity.eval(local)) * tint.a * t.envelope(local)
					* l->flickerAt(local, t.id));
				for (float v : { pos.x, pos.y, pos.z, dir.x, dir.y, dir.z, std::max(0.f, l->range.eval(local)) * scale, color.r, color.g,
						 color.b })
					samples.push_back(finiteOr0(v));
			}
			j["type"] = "light";
			j["spot"] = l->kind == LightKind::Spot;
			j["cone"] = std::clamp(finiteOr0(l->cone), 1.f, 89.f);
			j["softness"] = std::clamp(finiteOr0(l->softness), 0.f, 1.f);
			j["samples"] = { { "offset", appendFloats(out.block, samples) }, { "count", frames }, { "stride", 10 } };
			tracksJson.push_back(std::move(j));
		} else if (const auto* d = t.as<DecalTrackData>()) {
			std::string why;
			const auto image = assets.texture(d->texture, &why);
			const int tilesX = std::clamp(d->tilesX, 1, 64), tilesY = std::clamp(d->tilesY, 1, 64);
			if (!image) {
				out.warnings.push_back(t.name + ": no texture " + d->texture + (why.empty() ? "" : " (" + why + ")"));
				continue;
			}
			if (image->width < tilesX || image->height < tilesY) {
				out.warnings.push_back(t.name + ": " + d->texture + " has fewer pixels than the atlas has tiles");
				continue;
			}
			// Godot's decals mix paint or add light: the see-through-adding modes
			// become light, the rest paint.
			const bool glow = t.blend == BlendMode::Additive || t.blend == BlendMode::Screen;
			if (!glow && t.blend != BlendMode::Alpha)
				out.warnings.push_back(t.name + ": Godot's decals have no " + toString(t.blend) + " blend: drawn as alpha");

			const float length = std::max(0.f, t.length());
			const int frames = int(std::ceil(length * fps - 1e-4f)) + 1;
			const int tiles = tilesX * tilesY;
			std::vector<float> samples;
			std::vector<int> shown;	// the pictures used, in first-use order: tile * 2, + 1 mirrored
			bool erodes = false;
			json emission = json::array();	// the glow map's strength a frame
			glm::vec3 lo(1e30f), hi(-1e30f);
			for (int f = 0; f < frames; ++f) {
				const float local = std::min(float(f) * dt, length);
				const glm::mat4 box = t.transform.eval(local) * glm::scale(glm::mat4(1.f), d->size);
				const glm::vec3 position(box[3]);
				glm::mat3 axes(box);
				glm::vec3 size(glm::length(axes[0]), glm::length(axes[1]), glm::length(axes[2]));
				for (int a = 0; a < 3; ++a)
					axes[a] = size[a] > 1e-9f ? axes[a] / size[a] : glm::mat3(1.f)[a];
				// A mirrored box has no rotation: turn it, and mirror the picture.
				const bool mirrored = glm::determinant(axes) < 0.f;
				if (mirrored) axes[0] = -axes[0];
				const glm::quat turn = glm::normalize(glm::quat_cast(axes));
				glm::vec4 color = t.tint.eval(local);
				color.a *= t.envelope(local);
				const int picture = atlasTile(d->frame.eval(local), tiles) * 2 + (mirrored ? 1 : 0);
				auto it = std::find(shown.begin(), shown.end(), picture);
				if (it == shown.end()) it = shown.insert(shown.end(), picture);
				erodes = erodes || d->erosion.eval(local) > 0.f;
				emission.push_back(std::max(finiteOr0(d->glow.eval(local)), 0.f));
				for (float v : { position.x, position.y, position.z, turn.x, turn.y, turn.z, turn.w, size.x, size.y, size.z,
						 color.r, color.g, color.b, color.a, float(it - shown.begin()) })
					samples.push_back(finiteOr0(v));
				const glm::vec3 reach(0.5f * glm::length(size) * std::max(1.f, live.reach(t.id, "scale")));
				lo = glm::min(lo, position - reach);
				hi = glm::max(hi, position + reach);
			}
			if (erodes)
				out.warnings.push_back(t.name + ": Godot's decals have no erosion: it is left out");

			// Godot's decals take a whole picture, so each tile gets its own.
			// `edit` changes the pixels, and `kind` says how: it is in the name.
			auto pictures = [&](const std::string& name, const ModelImage& from, const std::string& kind, auto edit) {
				const int w = from.width / tilesX, h = from.height / tilesY;
				const std::string source = isBuiltinParticleTexture(name) ? "builtin:" + name : "texture:" + assets.resolve(name);
				json names = json::array();
				for (int picture : shown) {
					const int tile = picture / 2;
					const bool mirrored = (picture & 1) != 0;
					std::vector<uint8_t> rgba(size_t(w) * size_t(h) * 4);
					for (int y = 0; y < h; ++y)
						std::memcpy(&rgba[size_t(y) * size_t(w) * 4],
							&from.rgba[(size_t((tile / tilesX) * h + y) * size_t(from.width) + size_t((tile % tilesX) * w)) * 4],
							size_t(w) * 4);
					if (mirrored)
						for (int y = 0; y < h; ++y)
							for (int x = 0; x < w / 2; ++x)
								std::swap_ranges(&rgba[(size_t(y) * size_t(w) + size_t(x)) * 4], &rgba[(size_t(y) * size_t(w) + size_t(x)) * 4] + 4,
									&rgba[(size_t(y) * size_t(w) + size_t(w - 1 - x)) * 4]);
					for (size_t px = 0; px < rgba.size(); px += 4)
						edit(&rgba[px], mirrored);
					const std::string part = (tiles > 1 ? "_" + std::to_string(tile) + "of" + std::to_string(tilesX) + "x"
													  + std::to_string(tilesY) : std::string())
						+ (mirrored ? "_mirrored" : "") + kind;
					const std::string file = "textures/" + slug(fs::path(name).stem().string()) + part + ".png";
					names.push_back(files.add(file, source + part, {}, encodePng(rgba, uint32_t(w), uint32_t(h))));
				}
				return names;
			};
			// A glow's picture is multiplied by its alpha, which Godot's emission ignores.
			j["textures"] = pictures(d->texture, *image, glow ? "_glow" : "_decal", [&](uint8_t* px, bool) {
				if (!glow) return;
				for (int ch = 0; ch < 3; ++ch)
					px[ch] = uint8_t((int(px[ch]) * int(px[3]) + 127) / 255);
			});

			// The surface maps, the same way. A decal that is all light has no
			// surface in Godot to give them to.
			auto map = [&](const std::string& name) -> std::shared_ptr<const ModelImage> {
				if (name.empty()) return nullptr;
				if (glow) {
					out.warnings.push_back(t.name + ": Godot's decals take no maps with " + toString(t.blend) + " blend: " + name
						+ " is left out");
					return nullptr;
				}
				const auto picture = assets.texture(name, &why);
				if (!picture)
					out.warnings.push_back(t.name + ": no texture " + name + (why.empty() ? "" : " (" + why + ")"));
				else if (picture->width < tilesX || picture->height < tilesY)
					out.warnings.push_back(t.name + ": " + name + " has fewer pixels than the atlas has tiles");
				else
					return picture;
				return nullptr;
			};
			// the settings Godot has no field for go into the pixels, so into the name
			auto setting = [](const char* kind, float v) {
				return std::string(kind) + (v == 1.f ? "" : "_" + std::to_string(std::lround(v * 100.f)));
			};
			if (d->lit) {
				const float relief = finiteOr0(d->relief), roughness = finiteOr0(d->roughness);
				if (const auto normals = map(d->reliefMap)) {
					j["normals"] = pictures(d->reliefMap, *normals, setting("_normal", relief), [&](uint8_t* px, bool mirrored) {
						glm::vec3 n = (glm::vec3(px[0], px[1], px[2]) - 128.f) / 127.f;
						n = glm::normalize(glm::vec3(n.x * relief * (mirrored ? -1.f : 1.f), n.y * relief, std::max(n.z, 0.05f)));
						for (int ch = 0; ch < 3; ++ch)
							px[ch] = uint8_t(std::lround(128.f + 127.f * n[ch]));
						px[3] = 255;	// the height: Godot has no use for it
					});
					if (d->depth > 0.f)
						out.warnings.push_back(t.name + ": Godot's decals have no depth: the relief is shaded, but flat");
				}
				const auto surface = map(d->surfaceMap);
				if (surface || (roughness < 1.f && !glow)) {
					ModelImage even;	// no map: one roughness all over
					even.width = 4 * tilesX;
					even.height = 4 * tilesY;
					even.rgba.resize(size_t(even.width) * size_t(even.height) * 4);
					for (size_t px = 0; px < even.rgba.size(); px += 4)
						even.rgba[px] = even.rgba[px + 1] = even.rgba[px + 3] = 255;
					j["orms"] = pictures(surface ? d->surfaceMap : "even", surface ? *surface : even, setting("_orm", roughness),
						[&](uint8_t* px, bool) {
							px[1] = uint8_t(std::lround(std::clamp(float(px[1]) * roughness, 0.f, 255.f)));
							px[3] = 255;	// what erosion takes last: Godot has no erosion
						});
				}
			}
			if (const auto light = map(d->glowMap)) {
				j["emissions"] = pictures(d->glowMap, *light, "_emission", [](uint8_t* px, bool) { px[3] = 255; });
				j["emission"] = emission;
			}
			grow(lo, hi);
			j["type"] = "decal";
			j["glow"] = glow;
			// Godot fades from normal_fade to 1 over (cos(tilt) + 1) / 2, so a wall
			// is at 0.5: anything lower would smear a limited decal onto it. At 0
			// Godot fades nothing, which is what no limit means.
			j["normalFade"] = d->maxSlope >= 90.f ? 0.f
				: std::clamp(std::cos(glm::radians(std::max(d->maxSlope, 0.f))), 0.5f, 0.999f);
			j["aabb"] = { lo.x, lo.y, lo.z, hi.x, hi.y, hi.z };
			j["samples"] = { { "offset", appendFloats(out.block, samples) }, { "count", frames }, { "stride", 15 } };
			tracksJson.push_back(std::move(j));
		} else if (const auto* snd = t.as<SoundTrackData>()) {
			if (snd->file.empty()) continue;
			const std::string path = assets.resolve(snd->file);
			if (!fileExists(path)) {
				out.warnings.push_back(t.name + ": missing " + snd->file);
				continue;
			}
			if (!isSoundFile(path)) {
				out.warnings.push_back(t.name + ": " + safeFileName(path) + " is not a .wav, .ogg or .mp3 sound: left out");
				continue;
			}
			const float length = std::max(0.f, t.length());
			const int frames = int(std::ceil(length * fps - 1e-4f)) + 1;
			std::vector<float> volume;
			for (int f = 0; f < frames; ++f) {
				const float local = std::min(float(f) * dt, length);
				volume.push_back(finiteOr0(std::max(0.f, snd->volume.eval(local)) * t.envelope(local)));
			}
			j["type"] = "sound";
			j["file"] = files.add("sounds/" + safeFileName(path), "copy:" + path, path);
			j["pitch"] = snd->pitch;
			j["loop"] = snd->loop;
			j["volume"] = { { "offset", appendFloats(out.block, volume) }, { "count", frames } };
			tracksJson.push_back(std::move(j));
		}
	}

	// ---- events, stages, loops ----
	json events = json::array();
	{
		struct Fired {
			float time;
			const Track* track;
			const EventKey* key;
		};
		std::vector<Fired> fired;
		for (const Track& t : effect.tracks) {
			const auto* ev = t.as<EventTrackData>();
			if (!ev || !effect.audible(t)) continue;
			for (const EventKey& k : ev->events) {
				const float at = t.start + k.time;
				if (k.time < 0.f || at >= t.end) continue;
				fired.push_back({ at, &t, &k });
			}
		}
		std::stable_sort(fired.begin(), fired.end(), [](const Fired& a, const Fired& b) { return a.time < b.time; });
		for (const Fired& f : fired)
			events.push_back({ { "time", seconds(f.time) }, { "name", f.key->name }, { "payload", f.key->payload }, { "track", f.track->id } });
	}
	json stages = json::array();
	for (size_t i = 0; i < effect.stages.size(); ++i)
		stages.push_back({ { "name", effect.stages[i].name }, { "start", seconds(effect.stages[i].start) },
			{ "end", seconds(effect.stageEnd(int(i))) }, { "loop", effect.stages[i].loop },
			{ "crossfade", seconds(effect.stageCrossfade(int(i))) } });
	json regionsJson = json::array();
	for (const Region& r : regions)
		regionsJson.push_back({ { "stage", r.stage }, { "start", seconds(r.start) }, { "end", seconds(r.end) },
			{ "crossfade", seconds(r.crossfade) }, { "period", seconds(r.period) }, { "loopStart", seconds(float(r.loopFirst) * dt) } });

	if (boundsMin.x > boundsMax.x) boundsMin = boundsMax = glm::vec3(0.f);
	out.manifest = { { "format", "fxforge.godot" }, { "version", kGodotBundleVersion }, { "name", effect.name },
		{ "duration", seconds(duration) }, { "loop", effect.loop }, { "loopCrossfade", seconds(effect.effectCrossfade()) }, { "fps", fps },
		{ "aabb", { boundsMin.x, boundsMin.y, boundsMin.z, boundsMax.x, boundsMax.y, boundsMax.z } },
		{ "stages", stages }, { "regions", regionsJson }, { "events", events }, { "parameters", live.list }, { "tracks", tracksJson } };
	pad4(out.block);
	return true;
}

bool writeGodotBundle(const GodotBundle& bundle, const std::string& dir, const std::string& name,
	std::vector<std::string>& written, std::string& error)
{
	std::error_code ec;
	const fs::path root(dir.empty() ? "." : dir);
	fs::create_directories(root, ec);
	auto put = [&](const fs::path& path, const void* data, size_t size) {
		fs::create_directories(path.parent_path(), ec);
		std::ofstream f(path, std::ios::binary | std::ios::trunc);
		if (f && size) f.write(static_cast<const char*>(data), std::streamsize(size));
		if (!f) {
			error = "cannot write " + path.string();
			return false;
		}
		return true;
	};

	const std::string text = bundle.manifest.dump(-1, ' ', false, json::error_handler_t::replace);
	std::vector<uint8_t> bytes = { 'F', 'X', 'G', 'D' };
	putU32(bytes, kGodotBundleVersion);
	putU32(bytes, uint32_t(text.size()));
	putU32(bytes, uint32_t(bundle.block.size()));
	bytes.insert(bytes.end(), text.begin(), text.end());
	bytes.insert(bytes.end(), bundle.block.begin(), bundle.block.end());
	const fs::path main = root / (name + ".fxbaked");
	if (!put(main, bytes.data(), bytes.size())) return false;
	written.push_back(main.generic_string());

	for (const GodotExportFile& file : bundle.files) {
		const fs::path to = root / fs::path(file.name);
		if (file.source.empty()) {
			if (!put(to, file.bytes.data(), file.bytes.size())) return false;
		} else {
			fs::create_directories(to.parent_path(), ec);
			if (fs::equivalent(file.source, to, ec)) {
				written.push_back(to.generic_string());
				continue;
			}
			ec.clear();
			fs::copy_file(file.source, to, fs::copy_options::overwrite_existing, ec);
			if (ec) {
				error = "cannot copy " + file.source + " to " + to.string();
				return false;
			}
		}
		written.push_back(to.generic_string());
	}
	return true;
}

bool readGodotBundle(const std::string& path, json& manifest, std::vector<uint8_t>& block, std::string& error)
{
	std::vector<uint8_t> bytes;
	if (!readFile(path, bytes)) {
		error = "cannot read " + path;
		return false;
	}
	if (bytes.size() < 16 || std::memcmp(bytes.data(), "FXGD", 4) != 0) {
		error = path + " is not a baked effect";
		return false;
	}
	const size_t textSize = getU32(bytes, 8), blockSize = getU32(bytes, 12);
	if (getU32(bytes, 4) != kGodotBundleVersion || textSize > bytes.size() - 16 || blockSize > bytes.size() - 16 - textSize) {
		error = path + " is damaged, or from another version";
		return false;
	}
	manifest = json::parse(bytes.begin() + 16, bytes.begin() + long(16 + textSize), nullptr, false);
	if (manifest.is_discarded()) {
		error = path + " has a damaged manifest";
		return false;
	}
	block.assign(bytes.begin() + long(16 + textSize), bytes.begin() + long(16 + textSize + blockSize));
	return true;
}

glm::vec4 godotTexel(const json& track, const std::vector<uint8_t>& block, int x, int y)
{
	const json& data = track["data"];
	const size_t offset = data["offset"].get<size_t>();
	const int width = data["width"].get<int>(), height = data["height"].get<int>();
	if (x < 0 || y < 0 || x >= width || y >= height) return glm::vec4(0.f);
	const size_t texel = size_t(y) * size_t(width) + size_t(x);
	const bool full = data["format"].get<std::string>() == "rgbaf";
	// a manifest that names more than the block holds (a cut-short file)
	if (offset + (texel + 1) * (full ? 16 : 8) > block.size()) return glm::vec4(0.f);
	if (full) {
		glm::vec4 v;
		std::memcpy(&v, block.data() + offset + texel * 16, 16);
		return v;
	}
	uint16_t h[4];
	std::memcpy(h, block.data() + offset + texel * 8, 8);
	return glm::vec4(glm::unpackHalf1x16(h[0]), glm::unpackHalf1x16(h[1]), glm::unpackHalf1x16(h[2]), glm::unpackHalf1x16(h[3]));
}

} // namespace fx
