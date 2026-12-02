#pragma once

// Draws an effect's render list into a rectangle of the window: a ground
// grid, glTF meshes (skinned on the GPU) and particles (sprites, or a model
// drawn per particle), each in the track's blend mode. Lines can be added
// for gizmos.

#include "core/player.h"
#include "render/camera.h"
#include "render/vk_context.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fx {

struct LineVertex {
	glm::vec3 pos;
	glm::vec4 color;
};

class Renderer3D {
public:
	bool init(vk::Context& ctx, std::string& error);
	void shutdown();

	/// Uploads what the list needs and fills this frame's buffers. Call once
	/// per frame, after Context::beginFrame and before record().
	void prepare(const RenderList& list, AssetCache& assets, const OrbitCamera& camera, float aspect,
		const std::vector<LineVertex>& lines, bool grid);
	/// Records the draws into `cmd`, in `rect` (framebuffer pixels), after
	/// clearing it to `background`.
	void record(VkCommandBuffer cmd, const VkRect2D& rect, const glm::vec3& background);

	size_t drawCalls() const { return m_drawCalls; }

private:
	struct GpuTexture {
		vk::Texture tex;
		VkDescriptorSet set = VK_NULL_HANDLE;
	};
	struct GpuModel {
		std::weak_ptr<const Model> source;
		vk::Buffer vertices, indices;
		std::vector<std::unique_ptr<GpuTexture>> images;
	};
	struct FrameData {
		vk::Buffer camera;
		vk::Buffer joints;
		vk::Buffer instances;
		vk::Buffer lines;
		VkDescriptorSet set = VK_NULL_HANDLE;
		size_t jointsCapacity = 0, instancesCapacity = 0, linesCapacity = 0;
	};
	struct MeshCmd {
		GpuModel* model;
		const ModelPrimitive* prim;
		glm::mat4 world;
		glm::vec4 color, emissive;
		int jointOffset;
		int jointCount;
		BlendMode blend;
		bool opaque;
		VkDescriptorSet texture;
		float depth;
	};
	/// One primitive of a mesh particle's model.
	struct ParticlePart {
		const ModelPrimitive* prim;
		glm::vec4 base;
		glm::vec4 node[3];	///< rows of the node's rest matrix
		VkDescriptorSet texture;
		bool seeThrough;	///< its material blends, so it never writes depth
	};
	struct ParticleCmd {
		VkDescriptorSet texture;
		GpuModel* model;	///< null = sprites
		BlendMode blend;
		glm::vec4 tint;
		glm::vec4 params, up, atlas;	///< as the shaders' PARTICLE_BATCH
		uint32_t first, count;
		uint32_t partFirst, partCount;	///< into m_particleParts
		bool solid;			///< Alpha mesh particles at full alpha: their solid parts write depth
	};

	bool createPipelines(std::string& error);
	VkPipeline makePipeline(VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout,
		const VkPipelineVertexInputStateCreateInfo& input, VkPrimitiveTopology topo, int blend, bool depthWrite);
	GpuTexture* makeTexture(const ModelImage& img, bool srgb);
	GpuTexture* particleTexture(const std::string& name, AssetCache& assets);
	GpuModel* model(const std::shared_ptr<const Model>& m);
	void ensure(vk::Buffer& buf, size_t& capacity, size_t bytes, VkBufferUsageFlags usage);
	void writeFrameSet(FrameData& f);

	vk::Context* m_ctx = nullptr;
	vk::Device m_dev;
	VkDescriptorPool m_pool = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_frameLayout = VK_NULL_HANDLE, m_texLayout = VK_NULL_HANDLE;
	VkPipelineLayout m_meshLayout = VK_NULL_HANDLE, m_particleLayout = VK_NULL_HANDLE, m_lineLayout = VK_NULL_HANDLE;
	VkPipeline m_linePipe = VK_NULL_HANDLE;
	VkPipeline m_meshOpaque = VK_NULL_HANDLE;
	VkPipeline m_meshPipe[kBlendModeCount]{};
	VkPipeline m_particlePipe[kBlendModeCount]{};
	VkPipeline m_particleMeshPipe[kBlendModeCount]{};
	VkPipeline m_particleMeshSolid = VK_NULL_HANDLE;	///< Alpha mesh particles that cover what is behind them: writes depth
	VkSampler m_sampler = VK_NULL_HANDLE;

	std::unique_ptr<GpuTexture> m_white;
	std::map<std::string, std::unique_ptr<GpuTexture>> m_particleTextures;
	std::map<const Model*, std::unique_ptr<GpuModel>> m_models;
	uint64_t m_assetGeneration = 0;
	FrameData m_frames[vk::Context::kFramesInFlight];

	// this frame
	std::vector<MeshCmd> m_meshCmds;
	std::vector<ParticleCmd> m_particleCmds;
	std::vector<ParticlePart> m_particleParts;
	uint32_t m_lineCount = 0;
	uint32_t m_frame = 0;
	size_t m_drawCalls = 0;
};

} // namespace fx
