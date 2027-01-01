#pragma once

// Bakes an effect for Godot: everything the player would compute is worked
// out here and written as plain sampled data, so the Godot side (the GDScript
// addon in godot/addons/fxforge) only looks things up.
//
//   NAME.fxbaked        the bundle: a JSON manifest and a block of numbers
//   textures/*.png      particle textures
//   models/*.glb        mesh tracks, each with its clips baked into one
//                       animation called "fx"; and the models of mesh particles
//   sounds/*            sound files, as they are
//
// Particles become a texture per track: a column per particle slot, four
// texel rows per frame (position and size; colour; velocity and rotation, or
// a quaternion for mesh particles; tile, erosion, a random number and a
// state). A shader reads two frames and blends them.
//
// A track has several clips in that texture:
//   linear   the timeline played straight through, by seeking
//   intro    for each loop (a looping stage, or a looping effect with a
//            crossfade): the real player from the loop's start, until the
//            particles born in its first lap are gone
//   loop     one lap's worth of particles, each followed until it dies and
//            wrapped round, so the lap repeats without a seam
//
// A ribbon is a texture too: a row a frame with the points of its paths, four
// texels each (position and the path's share of the width; colour; direction
// and metres from the head; age as a share of the recorded span, last point, lap
// and the point's number from the head, counted from 1). The
// points stay where they are while the ribbon moves on, so the shader draws
// the next frame's and cuts them at the time in between. A loop's `intro` runs
// until the ribbon repeats, `loop` is the lap after it, and `laps` is a later
// lap of an effect that loops with no crossfade.
//
// Lights, meshes, decals and sounds are samples over their clip.
//
// A parameter keeps the links the addon can act on, each on a `slot` of a
// track: tint, scale, size, emissive, width, intensity, range or volume. The
// track's data holds what the parameter acts on, without its value. Links to
// anything else are baked in at the saved value.
//
// The bundle's layout (little-endian):
//   "FXGD", u32 version, u32 JSON bytes, u32 block bytes, JSON, block.
// Offsets in the manifest count from the start of the block.

#include "core/assets.h"
#include "core/effect.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace fx {

inline constexpr uint32_t kGodotBundleVersion = 2;

struct GodotExportOptions {
	/// Frames kept per second. The simulation steps at 60, so 30 and 60 keep
	/// the motion even.
	float fps = 30.f;
	/// 32-bit floats instead of 16: twice the size, for effects many metres wide.
	bool fullFloat = false;
	/// The longest a loop is followed while its particles die, in seconds.
	float maxLoopTail = 30.f;
};

/// A file to put beside the bundle: made here (`bytes`) or copied (`source`).
struct GodotExportFile {
	std::string name;	///< relative to the bundle, with forward slashes
	std::string source;
	std::vector<uint8_t> bytes;
};

struct GodotBundle {
	nlohmann::json manifest;
	std::vector<uint8_t> block;
	std::vector<GodotExportFile> files;
	std::vector<std::string> warnings;
};

/// A bundle's name from an effect's file or display name: no folders, no
/// extension, only letters, digits, dash and underscore.
std::string godotBundleName(const std::string& from);

/// Bakes the effect. `assets` finds its models, caches and textures; `name`
/// starts the names of the files made for this effect alone.
bool bakeForGodot(const Effect& effect, AssetCache& assets, const std::string& name, const GodotExportOptions& options,
	GodotBundle& out, std::string& error);

/// Writes the bundle as `dir/name.fxbaked` with its files beside it.
/// `written` gets every path, the bundle first.
bool writeGodotBundle(const GodotBundle& bundle, const std::string& dir, const std::string& name,
	std::vector<std::string>& written, std::string& error);

/// Reads a bundle back: its manifest and block.
bool readGodotBundle(const std::string& path, nlohmann::json& manifest, std::vector<uint8_t>& block, std::string& error);

/// One texel of a particle track's data, whatever its float size.
/// `track` is the track's entry in the manifest.
glm::vec4 godotTexel(const nlohmann::json& track, const std::vector<uint8_t>& block, int x, int y);

/// A glTF file (.glb or .gltf) with its animations replaced by one called
/// "fx": `times` in seconds, and for each node in `nodes` a translation,
/// rotation (xyzw) and scale per time. False when the file is not glTF.
struct GltfBakedNode {
	int node = -1;
	std::vector<glm::vec3> translation;
	std::vector<glm::vec4> rotation;
	std::vector<glm::vec3> scale;
};
bool rewriteGltfAnimation(const std::string& sourcePath, const std::vector<float>& times,
	const std::vector<GltfBakedNode>& nodes, std::vector<uint8_t>& out, bool& binary, std::string& error);

} // namespace fx
