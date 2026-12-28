#pragma once

// Loads and caches the files effects refer to: glTF models, bake caches and
// textures. Relative paths resolve against the effect's folder first, then
// the search paths in the order they were added.

#include "core/bake.h"
#include "core/model.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fx {

/// Builtin particle textures: dot, spark, smoke, ring, star, shard (64x64
/// RGBA, white with the shape in alpha) and puffs, a 4x4 atlas of a puff of
/// smoke coming apart (256x256). Then at 128 texels a tile, with brightness
/// in the colour: flames (a 4x4 looping flipbook of churning fire), tongues
/// (the same of a flame drawn to a point, for sprites that follow their
/// motion), billow (a 4x4 atlas of lumpy smoke rolling out and breaking up),
/// glow (a soft halo) and scorch (a burn mark). Unknown names give the dot.
ModelImage builtinParticleTexture(const std::string& name);
bool isBuiltinParticleTexture(const std::string& name);
const std::vector<std::string>& builtinParticleTextureNames();

/// The triangles of a model in its rest pose, for emitting particles from
/// its surface. Skinned meshes are taken as modelled.
std::shared_ptr<const EmitSurface> buildEmitSurface(const Model& model);

/// The folder part of a path, with a trailing slash ("" for a bare name).
std::string directoryOf(const std::string& path);
bool fileExists(const std::string& path);

class AssetCache {
public:
	void setBaseDir(const std::string& dir) { m_baseDir = dir; }
	const std::string& baseDir() const { return m_baseDir; }
	void addSearchPath(const std::string& dir);

	/// The first existing file for `name`; `name` itself if absolute or not found.
	std::string resolve(const std::string& name) const;

	std::shared_ptr<const Model> model(const std::string& name, std::string* error = nullptr);
	std::shared_ptr<const BakeCache> bake(const std::string& name, std::string* error = nullptr);
	/// The surface of a model to emit particles from.
	std::shared_ptr<const EmitSurface> emitSurface(const std::string& name, std::string* error = nullptr);
	/// A file texture, or a builtin particle texture by name.
	std::shared_ptr<const ModelImage> texture(const std::string& name, std::string* error = nullptr);

	/// Forgets one file (after it changed on disk) or everything.
	void invalidate(const std::string& name);
	void clear();
	/// Goes up whenever cached content changes; renderers re-upload on change.
	uint64_t generation() const { return m_generation; }

private:
	template <class T, class Load>
	std::shared_ptr<const T> get(std::map<std::string, std::shared_ptr<const T>>& cache, const std::string& name,
		std::string* error, Load&& load);

	std::string m_baseDir;
	std::vector<std::string> m_searchPaths;
	std::map<std::string, std::shared_ptr<const Model>> m_models;
	std::map<std::string, std::shared_ptr<const BakeCache>> m_bakes;
	std::map<std::string, std::shared_ptr<const ModelImage>> m_textures;
	struct SurfaceEntry {
		std::shared_ptr<const Model> model;	///< the model it was built from: a reload builds it again
		std::shared_ptr<const EmitSurface> surface;
	};
	std::map<std::string, SurfaceEntry> m_surfaces;	///< by resolved path
	std::map<std::string, std::string> m_failed;	///< resolved path -> error, so a missing file is not retried every frame
	uint64_t m_generation = 1;
};

} // namespace fx
