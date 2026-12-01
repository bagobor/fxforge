#pragma once

// glTF 2.0 models: meshes, materials, node hierarchy, skins and TRS
// animations, loaded into plain arrays a renderer can upload.

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace fx {

struct ModelVertex {
	glm::vec3 pos{ 0.f };
	glm::vec3 normal{ 0.f, 1.f, 0.f };
	glm::vec2 uv{ 0.f };
	glm::u16vec4 joints{ 0 };
	glm::vec4 weights{ 0.f };
};

struct ModelImage {
	int width = 0, height = 0;
	std::vector<uint8_t> rgba;
};

struct ModelMaterial {
	std::string name;
	glm::vec4 baseColor{ 1.f };
	int baseColorImage = -1;	///< index into images
	glm::vec3 emissive{ 0.f };
	bool doubleSided = false;
	bool blend = false;			///< alphaMode BLEND
};

struct ModelPrimitive {
	uint32_t firstIndex = 0;	///< into Model::indices
	uint32_t indexCount = 0;
	int32_t vertexOffset = 0;	///< into Model::vertices
	int material = -1;
	bool skinned = false;
};

struct ModelMesh {
	std::string name;
	std::vector<ModelPrimitive> primitives;
};

struct NodePose {
	glm::vec3 t{ 0.f };
	glm::quat r{ 1.f, 0.f, 0.f, 0.f };
	glm::vec3 s{ 1.f };
};

struct ModelNode {
	std::string name;
	int parent = -1;
	std::vector<int> children;
	NodePose rest;
	int mesh = -1;
	int skin = -1;
};

struct ModelSkin {
	std::vector<int> joints;
	std::vector<glm::mat4> inverseBind;
};

struct AnimSampler {
	enum class Mode : uint8_t { Step, Linear, CubicSpline } mode = Mode::Linear;
	std::vector<float> times;
	std::vector<glm::vec4> values;	///< xyz for T/S, xyzw quaternion for R; 3 per key for cubic
};

struct AnimChannel {
	enum class Path : uint8_t { Translation, Rotation, Scale } path = Path::Translation;
	int node = -1;
	int sampler = -1;
};

struct ModelAnimation {
	std::string name;
	float duration = 0.f;
	std::vector<AnimSampler> samplers;
	std::vector<AnimChannel> channels;
};

class Model {
public:
	bool load(const std::string& path, std::string& error);

	/// The rest pose of every node.
	std::vector<NodePose> restPose() const;
	/// Overwrites the animated channels of `pose` with the animation at t.
	void sample(int animation, float t, std::vector<NodePose>& pose) const;
	/// a = mix(a, b, w), node by node (slerp for rotations).
	static void blend(std::vector<NodePose>& a, const std::vector<NodePose>& b, float w);
	/// Node-to-model matrices for a pose.
	void globals(const std::vector<NodePose>& pose, std::vector<glm::mat4>& out) const;
	/// Joint matrices of a skin, relative to the mesh node `meshNode`.
	void jointMatrices(int skin, int meshNode, const std::vector<glm::mat4>& globals, std::vector<glm::mat4>& out) const;

	int findAnimation(const std::string& name) const;

	std::string path;
	std::vector<ModelVertex> vertices;
	std::vector<uint32_t> indices;
	std::vector<ModelMesh> meshes;
	std::vector<ModelMaterial> materials;
	std::vector<ModelImage> images;
	std::vector<ModelNode> nodes;
	std::vector<int> roots;			///< nodes of the default scene
	std::vector<ModelSkin> skins;
	std::vector<ModelAnimation> animations;
	glm::vec3 boundsMin{ 0.f }, boundsMax{ 0.f };	///< of the rest pose
};

} // namespace fx
