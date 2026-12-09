#pragma once

// What the browser build's 3D picture draws this frame, worked out once for
// both backends (WebGPU in scene_renderer.cpp, WebGL 2 in
// scene_renderer_gl.cpp): the camera block, one push block a draw, the
// particle instances, and the draws in order with the shader, blend and
// depth write each needs.
//
// The order follows the native vsd backend: the solid meshes vsd takes
// ("body", lit by vsd's lighting), the lines, the other opaque meshes, the
// see-through ones back to front, then the particle batches.

#include <core/player.h>
#include <render/camera.h>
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
	glm::vec3 background{ 0.f };	///< display colour behind the scene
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

/// The shaders' camera block (std140 and WGSL's uniform layout agree).
struct CameraUBO {
	glm::mat4 viewProj;	///< clip space y-up, depth 0..1
	glm::vec4 camPos, camRight, camUp, lightDir;
	glm::vec4 lightPos, lightColor, ambient, fog;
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

struct SceneDraw {
	enum class Shader : uint8_t { Mesh, Body, Sprites, MeshParticles };
	Shader shader = Shader::Mesh;
	int blend = -1;			///< -1 opaque, else an fx::BlendMode
	bool depthWrite = false;
	const fx::Model* model = nullptr;	///< the geometry; null for sprites
	int image = -1;			///< the model's base colour image; -1 white
	const std::string* texture = nullptr;	///< sprites: the particle texture's name
	uint32_t push = 0;		///< index into ScenePlan::pushes
	uint32_t first = 0, count = 0;	///< index range (meshes), vertices (sprites)
	int32_t baseVertex = 0;
	uint32_t firstInstance = 0, instances = 1;
};

struct ScenePlan {
	CameraUBO camera{};
	std::vector<SceneDraw> draws;
	std::vector<PushBlock> pushes;
	std::vector<ParticleInstance> instances;
	/// Every model a draw uses, so a backend can make its buffers first.
	std::vector<std::shared_ptr<const fx::Model>> models;
	/// The lines go in before draws[lineDrawIndex] (after the body meshes).
	size_t lineDrawIndex = 0;
};

/// A model whose geometry a backend can draw.
inline bool drawable(const fx::Model* m)
{
	return m && !m->vertices.empty() && !m->indices.empty();
}

class ScenePlanner {
public:
	void plan(const SceneFrame& frame, ScenePlan& out);

private:
	bool opaqueImage(const std::shared_ptr<const fx::Model>& m, int image);
	bool drawnByVsd(const fx::MeshDraw& md, const fx::MeshNodeDraw& nd);

	std::map<std::pair<const fx::Model*, int>, std::pair<std::weak_ptr<const fx::Model>, bool>> m_opaqueImages;
};

} // namespace fx::web
