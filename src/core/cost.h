#pragma once
// What an effect asks of a machine, counted from what it draws: how many
// times its particles cover the picture, triangles, and the size of its
// textures and models. The same on every machine, unlike a measured time.

#include "core/assets.h"
#include "core/player.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace fx {

/// Where the picture is taken from.
struct FillView {
	glm::mat4 view{ 1.f };
	float fov = 45.f;	///< vertical, degrees
	float aspect = 16.f / 9.f;
	float nearZ = 0.05f;
};

struct TrackCost {
	float fill = 0.f;		///< area its sprites cover, 1 = the whole picture once
	size_t particles = 0;
	size_t triangles = 0;	///< of meshes, and of particles drawn as meshes
	/// Its particles exist only on the GPU, so the fill leaves them out.
	bool fillUnknown = false;
};

struct FrameCost {
	std::map<uint32_t, TrackCost> tracks;	///< by id
	float fill = 0.f;		///< of all tracks
	float overdraw = 0.f;	///< most sprites over each other anywhere in the picture
	size_t triangles = 0;
};

/// Counts one frame. A sprite counts as its whole square facing the camera,
/// the transparent corners of its texture included: that is what a GPU
/// shades.
FrameCost frameCost(const RenderList& list, const FillView& view);

/// Adds up the files a list draws with, each once however many tracks and
/// frames use it.
class AssetCost {
public:
	void add(const RenderList& list, AssetCache& assets);
	size_t textureBytes() const { return m_textureBytes; }	///< RGBA8, without mips
	size_t modelBytes() const { return m_modelBytes; }		///< vertices and indices

private:
	void texture(const std::shared_ptr<const ModelImage>& image);
	void model(const std::shared_ptr<const Model>& model);

	std::set<std::shared_ptr<const void>> m_seen;
	std::set<std::string> m_names;
	size_t m_textureBytes = 0, m_modelBytes = 0;
};

} // namespace fx
