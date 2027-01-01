#pragma once

// Draws an effect's render list into a rectangle of the window: a ground
// grid, glTF meshes (skinned on the GPU), decals projected onto the ground and
// the solid meshes, and particles (sprites, or a model
// drawn per particle), each in the track's blend mode. Lines can be added
// for gizmos.

#include "core/player.h"
#include "render/camera.h"
#include "render/line_vertex.h"
#include "render/fluid_surface.h"
#include "render/gpu_particles.h"
#include "render/vk_context.h"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sfx {
class Package;
}
namespace sfx::vk {
class Effect;
}

namespace fx {

/// The render pass Renderer3D's pipelines draw in.
struct Renderer3DTarget {
	VkRenderPass renderPass = VK_NULL_HANDLE;
	uint32_t subpass = 0;
	VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;

	bool operator==(const Renderer3DTarget&) const = default;
};

/// Another renderer's cube shadow maps, which recordShadow() draws this
/// frame's casters into (see vsd::Renderer::ShadowDrawTarget).
struct Renderer3DShadowTarget {
	VkRenderPass renderPass = VK_NULL_HANDLE;	///< none: no shadow pipelines
	uint32_t subpass = 0;
	uint32_t colorAttachments = 1;	///< written: the first one's R only
	bool multiview = false;			///< one pass for every face, the view from gl_ViewIndex
	VkFormat colorFormat = VK_FORMAT_UNDEFINED;	///< part of the key: a new pass can reuse a handle
	VkFormat depthFormat = VK_FORMAT_UNDEFINED;

	bool operator==(const Renderer3DShadowTarget&) const = default;
};

/// Which reference lines prepare() adds under the effect.
enum class GridLines { None, Full, Axes };

/// What a frame looks like besides the render list.
struct Renderer3DFrame {
	const RenderList* list = nullptr;
	AssetCache* assets = nullptr;
	const OrbitCamera* camera = nullptr;
	float aspect = 1.f;
	const std::vector<LineVertex>* lines = nullptr;	///< gizmos, may be null
	GridLines grid = GridLines::Full;
	glm::vec3 lightDir{ 0.4f, 1.f, 0.6f };	///< towards the key light
	/// Mesh nodes another renderer draws: (index into list->meshes, index into
	/// that MeshDraw's nodes). May be empty.
	std::function<bool(size_t mesh, size_t node)> skipNode;
	/// Of the skipped nodes, those that still write depth (no colour), so
	/// effects behind what the other renderer drew are hidden. May be empty.
	/// The other skipped nodes are its glass: they hide decals and nothing else.
	std::function<bool(size_t mesh, size_t node)> depthOnlyNode;
	/// Half the size of a ground square at y = 0 that writes depth only
	/// (another renderer's ground); 0 for none.
	float groundDepth = 0.f;
	glm::vec3 groundColor{ 0.f };	///< that ground's linear colour, for the effect's lights on it
	VkExtent2D extent{};	///< of the rectangle record() gets, for a liquid's own targets
	glm::vec3 background{ 0.f };	///< display colour, for what a liquid mirrors
	bool hdr = false;		///< the target is R16G16B16A16_SFLOAT and keeps what passes 1 (GlowView)
};

class Renderer3D {
public:
	Renderer3D();
	~Renderer3D();
	Renderer3D(const Renderer3D&) = delete;
	Renderer3D& operator=(const Renderer3D&) = delete;

	/// Draws in the window's render pass until setTarget() says otherwise.
	bool init(vk::Context& ctx, std::string& error);
	void shutdown();
	/// Rebuilds every pipeline from a new cook of fx.slang (hot reload), after
	/// waiting for the GPU. False, with the old pipelines kept and `error`
	/// set, when the package does not fit: its descriptor sets or push block
	/// differ from the running ones (those need a restart), or a pipeline
	/// cannot be made.
	bool reloadShaders(const sfx::Package& package, std::string& error);

	/// Rebuilds the pipelines for another render pass, when it differs from
	/// the current one.
	bool setTarget(const Renderer3DTarget& target, std::string& error);
	const Renderer3DTarget& target() const { return m_target; }

	/// Builds the shadow caster pipelines for another render pass (none for
	/// a null one), when it differs from the current one.
	bool setShadowTarget(const Renderer3DShadowTarget& target, std::string& error);

	/// Uploads what the list needs and fills this frame's buffers. Call once
	/// per frame, after Context::beginFrame and before record().
	void prepare(const Renderer3DFrame& frame);
	/// Records the draws into `cmd`, in `rect` (framebuffer pixels), after
	/// clearing it to `background` when that is given.
	void record(VkCommandBuffer cmd, const VkRect2D& rect, const glm::vec3* background);

	/// Whether the frame has a liquid that can bend what is behind it. Then
	/// instead of record(): recordBehind(), end the pass, takeBackdrop() with
	/// the picture (see FluidSurface::takeBackdrop), and recordFront() in a
	/// compatible pass that keeps colour and depth. record() alone draws the
	/// same without the bending.
	bool wantsBackdrop() const { return m_surfaceAt != kNoSurface; }
	void recordBehind(VkCommandBuffer cmd, const VkRect2D& rect, const glm::vec3* background);
	void takeBackdrop(VkCommandBuffer cmd, VkImage image);
	void recordFront(VkCommandBuffer cmd, const VkRect2D& rect);

	/// Records the frame's shadow casters into one view of the shadow target
	/// (UINT32_MAX: every view, with multiview): meshes that are lit, in a
	/// covering blend mode and at least half opaque, and lit mesh particles
	/// that are; sprites cast nothing. Texels under half opacity after the base
	/// texture, and eroded ones, cast nothing either. For view v the light is
	/// v / 6, `faceViewProj` has `viewCount` matrices and `lightPos` a
	/// position and far plane per light. After prepare(), in the shadow
	/// target's pass, with the viewport set.
	void recordShadow(VkCommandBuffer cmd, uint32_t view, uint32_t viewCount,
		const glm::mat4* faceViewProj, const glm::vec4* lightPos);

	/// Whether it solves the dynamic and fluid particles of a RenderList itself
	/// (EffectPlayer::Solve::Renderer). Without compute they need Solve::Here.
	bool solvesParticles() const { return m_gpuParticles != nullptr; }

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
		vk::Buffer decals;	///< an instance per decal
		vk::Buffer shadow;	///< the shadow shaders' faces and lights
		VkDescriptorSet set = VK_NULL_HANDLE;
		size_t jointsCapacity = 0, instancesCapacity = 0, linesCapacity = 0, decalsCapacity = 0;
	};
	struct MeshCmd {
		GpuModel* model;
		const ModelPrimitive* prim;
		glm::mat4 world;
		glm::vec4 color, emissive;
		glm::vec4 base, tint;	///< the material's colour and the track's, which make up `color`
		bool doubleSided;
		int jointOffset;
		int jointCount;
		BlendMode blend;
		bool opaque;
		bool castsShadow;
		bool depthOnly;	///< drawn by another renderer: depth, no colour
		VkDescriptorSet texture;
		float depth;
		bool receivesDecals;	///< solid, so a decal can lie on it
	};
	struct DecalCmd {
		VkDescriptorSet texture, maps;
		BlendMode blend;
		glm::mat4 ground;	///< places the ground square under the decal
		bool onGround, onMeshes;
		uint32_t instance;	///< into FrameData::decals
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
		VkBuffer instances;	///< FrameData's, or GpuParticles'
		uint32_t first, count;
		uint32_t partFirst, partCount;	///< into m_particleParts
		bool solid;			///< Alpha mesh particles at full alpha: their solid parts write depth
		bool castsShadow;
		bool ribbon;		///< strips from point to point, `count` of them
		bool surface;		///< part of the liquid that m_fluid draws
		float smoothing;
	};

	bool createPipelines(std::string& error);
	void destroyPipelines();
	bool createShadowPipelines(std::string& error);
	void destroyShadowPipelines();
	/// A pipeline of `technique` (fx.slang) for m_target, in `blend` (-2 depth
	/// only, no colour; -1 opaque; else a BlendMode).
	VkPipeline makePipeline(const char* technique, int blend, bool depthWrite, bool lines = false);
	VkPipeline makePipeline(const char* technique, int blend, bool depthWrite, bool lines,
		const Renderer3DTarget& target, uint32_t colorTargets);
	/// Measures the frame's liquid, outside the pass. Without one, or without
	/// the memory for it, its particles stay sprites.
	void prepareSurface(const Renderer3DFrame& frame);
	void drawGroundDepth(VkCommandBuffer cmd, VkPipeline pipeline);
	/// The particle draws from `first` up to `last`.
	void recordParticles(VkCommandBuffer cmd, size_t first, size_t last);
	/// Call before each draw that blends by `next`: a target of floats keeps
	/// what a subtract draw takes below 0, where an 8-bit one stops. Cutout
	/// stands for a draw that covers, and for the end of a pass. True if it
	/// drew, so that the next draw has everything to bind again.
	bool keepAboveZero(VkCommandBuffer cmd, BlendMode next);
	GpuTexture* makeTexture(const ModelImage& img, bool srgb);
	GpuTexture* particleTexture(const std::string& name, AssetCache& assets);
	/// The set holding a decal's relief, surface and glow maps, white for none.
	using DecalMapNames = std::array<std::string, 3>;	///< relief, surface, glow
	void keepDecalMaps(const std::vector<DecalDraw>& decals);
	VkDescriptorSet decalMaps(const DecalDraw& d, AssetCache& assets);
	GpuModel* model(const std::shared_ptr<const Model>& m);
	void ensure(vk::Buffer& buf, size_t& capacity, size_t bytes, VkBufferUsageFlags usage);
	void writeFrameSet(FrameData& f);
	void prepareDecals(const Renderer3DFrame& frame, FrameData& f);

	vk::Context* m_ctx = nullptr;
	Renderer3DTarget m_target;
	vk::Device m_dev;
	VkDescriptorPool m_pool = VK_NULL_HANDLE;
	/// fx.slang's package (fx_single without multiview). m_fx lives from
	/// init() to shutdown() and owns the descriptor set layouts; m_fxMain and
	/// m_fxShadow own the pipelines for the current target and shadow target,
	/// and go with them.
	std::unique_ptr<sfx::vk::Effect> m_fx, m_fxMain, m_fxShadow;
	/// The package m_fxMain and m_fxShadow are made from: m_fx's, or the last
	/// one reloadShaders() took.
	std::unique_ptr<sfx::Package> m_package;
	VkDescriptorSetLayout m_frameLayout = VK_NULL_HANDLE, m_texLayout = VK_NULL_HANDLE, m_decalMapLayout = VK_NULL_HANDLE;	///< m_fx's
	/// m_fxMain's, one per technique; every one has both sets and the push range.
	VkPipelineLayout m_meshLayout = VK_NULL_HANDLE, m_particleLayout = VK_NULL_HANDLE, m_lineLayout = VK_NULL_HANDLE;
	VkPipelineLayout m_decalLayout = VK_NULL_HANDLE;
	VkPipelineLayout m_meshShadowLayout = VK_NULL_HANDLE, m_particleShadowLayout = VK_NULL_HANDLE;	///< m_fxShadow's
	VkShaderStageFlags m_pushStages = 0;	///< the package's push range
	VkPipeline m_linePipe = VK_NULL_HANDLE;
	VkPipeline m_meshOpaque = VK_NULL_HANDLE;
	VkPipeline m_meshPipe[kBlendModeCount]{};
	VkPipeline m_particlePipe[kBlendModeCount]{};
	VkPipeline m_ribbonPipe[kBlendModeCount]{};
	VkPipeline m_decalPipe[kBlendModeCount]{};
	VkPipeline m_lightPipe = VK_NULL_HANDLE;
	VkPipeline m_floorPipe = VK_NULL_HANDLE;	///< raises what is below 0 to 0, see keepAboveZero()
	VkPipeline m_particleMeshPipe[kBlendModeCount]{};
	VkPipeline m_particleMeshSolid = VK_NULL_HANDLE;	///< Alpha mesh particles that cover what is behind them: writes depth
	VkPipeline m_meshDepth = VK_NULL_HANDLE, m_groundDepth = VK_NULL_HANDLE;	///< depth only, no colour
	bool m_pipelinesOk = false;	///< every pipeline above was built for m_target
	Renderer3DShadowTarget m_shadowTarget;
	VkPipeline m_meshShadow = VK_NULL_HANDLE, m_particleMeshShadow = VK_NULL_HANDLE;
	VkSampler m_sampler = VK_NULL_HANDLE;

	std::unique_ptr<GpuParticles> m_gpuParticles;	///< null when the device cannot
	std::unique_ptr<FluidSurface> m_fluid;	///< null when the device cannot
	VkPipeline m_fluidPipe = VK_NULL_HANDLE;	///< m_fluid's, for m_target
	VkPipeline m_meshMeasure = VK_NULL_HANDLE, m_groundMeasure = VK_NULL_HANDLE;	///< depth only, in m_fluid's pass
	std::unique_ptr<GpuTexture> m_white;
	vk::Buffer m_quadVertices, m_quadIndices;	///< a unit square on XZ: the ground under a decal
	std::map<std::string, std::unique_ptr<GpuTexture>> m_particleTextures;
	std::map<DecalMapNames, VkDescriptorSet> m_decalMaps;
	std::map<const Model*, std::unique_ptr<GpuModel>> m_models;
	uint64_t m_assetGeneration = 0;
	FrameData m_frames[vk::Context::kFramesInFlight];

	// this frame
	std::vector<MeshCmd> m_meshCmds;
	/// Glass another renderer drew. Decals draw after it, so its depth keeps
	/// them off it; nothing else is hidden by it.
	std::vector<MeshCmd> m_glassCmds;
	std::vector<DecalCmd> m_decalCmds;
	std::vector<ParticleCmd> m_particleCmds;
	std::vector<ParticlePart> m_particleParts;
	static constexpr size_t kNoSurface = SIZE_MAX;
	/// The liquid is drawn in the place of this particle draw, the first of
	/// its tracks; the others of its tracks draw nothing.
	size_t m_surfaceAt = kNoSurface;
	bool m_lightsShown = false;
	std::optional<glm::mat4> m_litGround;	///< places the ground square where the lights reach
	glm::vec3 m_groundColor{ 0.f };
	uint32_t m_lineCount = 0;
	uint32_t m_groundCount = 0;	///< depth-only ground vertices, after the lines
	uint32_t m_frame = 0;
	size_t m_drawCalls = 0;
	bool m_hdr = false;	///< the target is one of floats
	bool m_belowZero = false;	///< a subtract draw has left it so, perhaps
};

} // namespace fx
