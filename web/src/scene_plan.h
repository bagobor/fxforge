#pragma once

// What the browser build's 3D picture draws this frame, worked out once for
// both backends (WebGPU in scene_renderer.cpp, WebGL 2 in
// scene_renderer_gl.cpp): the camera block, one push block a draw, the
// particle instances, the draws in order with the shader, blend and depth
// write each needs, the decals, and the fluid tracks that make one liquid surface.
//
// The order follows the native vsd backend: the solid meshes vsd takes
// ("body", lit by vsd's lighting), the lines, the other opaque meshes, the
// decals on all of those and on the ground, the see-through meshes back to
// front, then the particle batches.

#include <core/player.h>
#include <render/camera.h>
#include <render/fluid_screen.h>
#include <render/line_vertex.h>

#include <array>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fx::web {

struct SceneFrame {
	const fx::RenderList* list = nullptr;
	fx::AssetCache* assets = nullptr;
	const fx::OrbitCamera* camera = nullptr;
	const std::vector<fx::LineVertex>* lines = nullptr;	///< may be null
	/// The model among the list's meshes that is the stage's ground
	/// (stage.h), null for none. Decals reach the ground at y = 0 with or
	/// without it, as far as it goes, so it does not count as a mesh to them.
	const fx::Model* ground = nullptr;
	glm::vec3 background{ 0.f };	///< display colour behind the scene
	fx::Glow glow;	///< the effect's; renderers that can't draw it leave it out
	uint32_t width = 0, height = 0;	///< the pass's pixels
	/// Where in the pass the scene goes, in pixels from its top left: x, y,
	/// width, height. Zero width or height: the whole pass. A rect is
	/// filled with `background` before the scene (the editor's viewport
	/// panel); the whole pass is cleared to it by the backend.
	glm::ivec4 rect{ 0 };

	bool hasRect() const { return rect.z > 0 && rect.w > 0; }
	float aspect() const
	{
		if (hasRect()) return float(rect.z) / float(rect.w);
		return height ? float(width) / float(height) : 1.f;
	}
};

/// The shaders' camera block: fx.slang's CameraData with FX_WEB (std140 and
/// WGSL's uniform layout agree).
struct CameraUBO {
	glm::mat4 viewProj;	///< clip space y-up, depth 0..1
	glm::vec4 camPos, camRight, camUp, lightDir;
	glm::vec4 sky;	///< rgb: the display colour behind the effect, for what decals mirror; w: 1 when the target keeps what passes 1
	glm::vec4 lightPos, lightColor, ambient, fog;	///< the bodies' lighting
	fx::LightBlock lights;
};

struct MeshPush {
	glm::mat4 model;
	glm::vec4 color;
	glm::vec4 emissive;
	glm::ivec4 info;	///< joint offset, blend, joint count
};

struct ParticlePush {
	glm::vec4 tint;
	glm::vec4 params;
	glm::vec4 up;
	glm::vec4 atlas;
	glm::vec4 base;
	glm::vec4 node[3];
};

/// fx.slang's push block, as eight vec4s: a MeshPush or a ParticlePush.
using PushBlock = std::array<glm::vec4, 8>;
static_assert(sizeof(ParticlePush) == sizeof(PushBlock) && sizeof(MeshPush) <= sizeof(PushBlock));

struct ParticleInstance {
	glm::vec4 posSize, color, velRot, extra;
};

/// A decal's own numbers, beside the MeshPush of the mesh it is drawn on:
/// fx.slang's per-instance DecalIn.
struct DecalBlock {
	glm::vec4 rows[3];	///< world -> the decal's unit box
	glm::vec4 color;
	glm::vec4 params;	///< x: blend mode + flags, y: erosion, z: edge width, w: cos(max slope)
	glm::vec4 tile;		///< corner and size, in texture space
	glm::vec4 surface;	///< x: relief, y: depth, z: roughness, w: glow
};

struct SceneDraw {
	enum class Shader : uint8_t { Mesh, Body, Decal, Sprites, Ribbons, MeshParticles };
	Shader shader = Shader::Mesh;
	int blend = -1;			///< -1 opaque, else an fx::BlendMode
	bool depthWrite = false;
	const fx::Model* model = nullptr;	///< the geometry; null for sprites and ribbons
	int image = -1;			///< the model's base colour image; -1 white
	const std::string* texture = nullptr;	///< sprites, ribbons and decals: the texture's name
	const fx::DecalDraw* decal = nullptr;	///< decals: for the names of its surface maps
	uint32_t decalBlock = 0;	///< decals: index into ScenePlan::decals
	uint32_t push = 0;		///< index into ScenePlan::pushes
	uint32_t first = 0, count = 0;	///< index range (meshes), vertices (sprites)
	int32_t baseVertex = 0;
	uint32_t firstInstance = 0, instances = 1;	///< a ribbon's reads one more, the point its strip ends at
};

/// The balls of a fluid track that is drawn as a surface.
struct SurfaceBalls {
	glm::vec4 tint{ 1.f };
	float stretch = 0.f, emissive = 0.f, smoothing = 0.f;
	uint32_t first = 0, count = 0;	///< in ScenePlan::instances
};

/// The uniform block of the liquid's shaders: fluid.slang's FluidFrame with
/// FX_WEB (std140 and WGSL's agree).
struct FluidUBO {
	fx::fluid::Frame frame;
	glm::vec4 backdrop;	///< the scene in the backdrop texture: corner and size, 0..1
};

struct ScenePlan {
	CameraUBO camera{};
	std::vector<SceneDraw> draws;
	std::vector<PushBlock> pushes;
	std::vector<DecalBlock> decals;
	std::vector<ParticleInstance> instances;
	/// Every model a draw uses, so a backend can make its buffers first.
	std::vector<std::shared_ptr<const fx::Model>> models;
	/// The lines go in before draws[lineDrawIndex] (after the body meshes).
	size_t lineDrawIndex = 0;
	/// The liquid of the frame, all of it one surface. It goes in before
	/// draws[surfaceDrawIndex] and shows what was drawn until then through it.
	std::vector<SurfaceBalls> surface;
	size_t surfaceDrawIndex = 0;
	glm::mat4 view{ 1.f }, proj{ 1.f };	///< fxforge's own, y-down in clip space
	glm::vec3 background{ 0.f };

	/// The liquid's uniforms for a scene `size` pixels big, at `corner` in a
	/// frame of `frame` pixels. `rowsUp`: the backend counts rows from the bottom.
	FluidUBO fluidUniforms(glm::uvec2 size, glm::uvec2 corner, glm::uvec2 frame, bool rowsUp) const;
};

/// What can hide the liquid: the solid meshes, by the depth they write.
inline bool hidesLiquid(const SceneDraw& d)
{
	return d.depthWrite && (d.shader == SceneDraw::Shader::Mesh || d.shader == SceneDraw::Shader::Body);
}

/// A model whose geometry a backend can draw.
inline bool drawable(const fx::Model* m)
{
	return m && !m->vertices.empty() && !m->indices.empty();
}

class ScenePlanner {
public:
	/// `surfaces`: the backend can draw liquid surfaces. Without it their
	/// tracks are sprites, as any other.
	void plan(const SceneFrame& frame, ScenePlan& out, bool surfaces);

private:
	bool opaqueImage(const std::shared_ptr<const fx::Model>& m, int image);
	bool drawnByVsd(const fx::MeshDraw& md, const fx::MeshNodeDraw& nd);
	/// Adds the frame's decals: each draws its receivers once more, `solids`
	/// (indices into out.draws) and the ground square.
	void planDecals(const SceneFrame& frame, const std::vector<size_t>& solids, ScenePlan& out);

	std::shared_ptr<const fx::Model> m_square;	///< 1 m on XZ: the ground under a decal

	std::map<std::pair<const fx::Model*, int>, std::pair<std::weak_ptr<const fx::Model>, bool>> m_opaqueImages;
};

} // namespace fx::web
