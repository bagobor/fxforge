#pragma once

// Dynamic and fluid particles solved in compute shaders (shaders/sim.slang).
//
// An EffectPlayer with Solve::Renderer puts a stream of simulation steps in
// its render list where the particles would be. Renderer3D hands each one to
// run(), which dispatches the steps nobody took yet and fills a buffer of
// instances. The particles never leave the GPU.

#include "core/player.h"
#include "render/vk_context.h"
#include "render/vk_utils.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sfx::vk {
class Effect;
}

namespace fx {

class GpuParticles {
public:
	/// One of the instances sim.slang writes: Renderer3D's ParticleInstance.
	static constexpr size_t kInstanceSize = 64;

	/// How the instances are to be written.
	struct Look {
		glm::vec3 eye{ 0.f };
		glm::vec3 up{ 0.f, 1.f, 0.f };
		bool mesh = false;		///< turned by a quaternion, as mesh particles are
		bool sorted = false;	///< back to front
		bool split = false;		///< sorted, with the ones at full alpha apart
	};
	/// Dead ones have an instance of no size.
	struct Drawn {
		VkBuffer instances = VK_NULL_HANDLE;	///< null: nothing to draw
		uint32_t count = 0;
		/// Split: the solid ones start at 0 and the rest here, `count` of each.
		uint32_t rest = 0;
	};

	GpuParticles();
	~GpuParticles();
	GpuParticles(const GpuParticles&) = delete;
	GpuParticles& operator=(const GpuParticles&) = delete;

	bool init(vk::Context& ctx, std::string& error);
	void shutdown();

	/// Once per frame, before its first run().
	void beginFrame();
	/// Records what `p` needs into `cmd`, outside a render pass. When the
	/// stream started in another renderer it is asked to start over, and
	/// nothing is drawn until it does.
	Drawn run(VkCommandBuffer cmd, const StreamedParticles& p, const Look& look);

private:
	enum Pass { Clear, Predict, SumBlocks, PlaceBlocks, PlaceCells, Scatter, SortCells, Density, Spread,
		Contacts, Apply, Speed, Touch, Settle, Spawn, File, Looks, kPassCount };

	/// The memory of one simulation. When its stream is gone the next one of
	/// its size takes it over: scrubbing back starts a simulation every frame.
	struct Sim {
		std::weak_ptr<SolverStream> stream;
		uint32_t capacity = 0, slots = 0;
		vk::Buffer state, grid, instances;
		vk::Buffer data[vk::Context::kFramesInFlight];
		size_t dataCapacity[vk::Context::kFramesInFlight]{};
		VkDescriptorPool pool = VK_NULL_HANDLE;
		VkDescriptorSet sets[vk::Context::kFramesInFlight]{};
		uint64_t usedAt = 0;
		bool fresh = true;		///< its memory still holds the last simulation
	};

	Sim* simFor(const std::shared_ptr<SolverStream>& stream, uint32_t capacity);
	void destroy(Sim& s);
	bool upload(Sim& s);
	void dispatch(VkCommandBuffer cmd, const Sim& s, Pass pass, uint32_t groups, uint32_t slots, uint32_t data,
		uint32_t arg = 0) const;
	void order(VkCommandBuffer cmd, const Sim& s, uint32_t slots, uint32_t data) const;
	void step(VkCommandBuffer cmd, const Sim& s, const EmitterParams& e, const SolverStep& now, uint32_t data) const;
	uint32_t writeCurves(const EmitterParams& e);
	uint32_t writeStep(const EmitterParams& e, const SolverStep& now, uint32_t curves);
	uint32_t writeLook(const StreamedParticles& p, const Look& look, uint32_t curves);

	vk::Context* m_ctx = nullptr;
	vk::Device m_dev;
	std::unique_ptr<sfx::vk::Effect> m_fx;
	VkPipeline m_pipes[kPassCount]{};
	VkPipelineLayout m_layout = VK_NULL_HANDLE;
	VkShaderStageFlags m_pushStages = 0;
	std::vector<std::unique_ptr<Sim>> m_sims;
	std::vector<glm::uvec4> m_data;	///< this run's, before it is uploaded
	uint64_t m_frameNumber = 0;
};

} // namespace fx
