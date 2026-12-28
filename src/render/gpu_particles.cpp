#include "render/gpu_particles.h"

#include "sim_sfxpkg.h"

#include <sfx/vk.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>

namespace fx {

namespace {

// SimPush in sim.slang.
struct SimPush {
	uint32_t capacity, slots, data, arg;
};

// sim.slang's fields per slot, arrays of the grid and look flags.
constexpr VkDeviceSize kStateFields = 6;
constexpr uint32_t kGridBlocks = 256;
constexpr VkDeviceSize kGridWords = solver::kGridCells + 1 + solver::kGridCells + kGridBlocks;
constexpr VkDeviceSize kGridWordsPerSlot = 3;
constexpr uint32_t kCurveSamples = 256;
constexpr uint32_t kLookMesh = 1, kLookSorted = 2, kLookSplit = 4;

/// A seek can ask for thousands of steps. They go to the GPU in submissions of
/// about this many dispatches, so that none runs into the driver's time limit.
constexpr int kMaxDispatches = 512;
/// ... and that write no more than about this to the data buffer (a step can
/// add its spawns to it, 4 MB of them): any device takes that much as storage.
constexpr size_t kMaxData = 4u << 20;
/// Memory whose simulation is gone is kept this many frames for the next one.
constexpr uint64_t kKeepFrames = 120;

glm::uvec4 bits(const glm::vec4& v) { return std::bit_cast<glm::uvec4>(v); }
glm::uvec4 bits(const glm::vec3& v, float w) { return bits(glm::vec4(v, w)); }
uint32_t bits(float v) { return std::bit_cast<uint32_t>(v); }

int substepsOf(const EmitterParams& e) { return std::clamp(e.physics.substeps, 1, kMaxPhysicsSubsteps); }
int iterationsOf(const EmitterParams& e) { return std::clamp(e.physics.iterations, 1, kMaxPhysicsIterations); }

/// Everything written before, by any stage that touches these buffers, is
/// seen by everything after.
void barrier(VkCommandBuffer cmd)
{
	VkMemoryBarrier b{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	const VkPipelineStageFlags ours = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	// vertex input: the frame before may still be drawing the instances
	vkCmdPipelineBarrier(cmd, ours | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, ours, 0, 1, &b, 0, nullptr, 0, nullptr);
}

} // namespace

GpuParticles::GpuParticles() = default;
GpuParticles::~GpuParticles() { shutdown(); }

bool GpuParticles::init(vk::Context& ctx, std::string& error)
{
	m_ctx = &ctx;
	m_dev = ctx.device();

	uint32_t families = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(m_dev.physical, &families, nullptr);
	std::vector<VkQueueFamilyProperties> family(families);
	vkGetPhysicalDeviceQueueFamilyProperties(m_dev.physical, &families, family.data());
	if (m_dev.queueFamily >= families || !(family[m_dev.queueFamily].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
		error = "the graphics queue has no compute";
		return false;
	}

	std::string packageError;
	std::optional<sfx::Package> package = sfx::Package::fromMemory(
		std::span(reinterpret_cast<const std::byte*>(sim_sfxpkg), sim_sfxpkg_size), &packageError);
	if (!package) {
		error = "simulation shaders: " + packageError;
		return false;
	}
	m_fx = std::make_unique<sfx::vk::Effect>(m_dev.device, std::move(*package));
	static constexpr const char* names[kPassCount] = { "clear", "predict", "sumBlocks", "placeBlocks", "placeCells",
		"scatter", "sortCells", "density", "spread", "contacts", "apply", "speed", "touch", "settle", "spawn", "file", "look" };
	for (int i = 0; i < kPassCount; ++i) {
		const sfx::PassRec* pass = m_fx->pass("sim", names[i]);
		const sfx::vk::PassLayout* layout = pass ? m_fx->layout(*pass) : nullptr;
		m_pipes[i] = layout && layout->pushSize >= sizeof(SimPush) ? m_fx->computePipeline(*pass) : VK_NULL_HANDLE;
		if (!m_pipes[i]) {
			error = std::string("simulation shader ") + names[i] + ": " + m_fx->error();
			shutdown();
			return false;
		}
		// the layouts of a package are interchangeable (sfx/vk.h)
		m_layout = layout->pipelineLayout;
		m_pushStages = layout->pushStages;
	}
	return true;
}

void GpuParticles::shutdown()
{
	if (!m_dev.device)
		return;
	if (!m_sims.empty()) m_ctx->waitIdle();
	for (auto& s : m_sims) destroy(*s);
	m_sims.clear();
	m_fx.reset();
	for (VkPipeline& p : m_pipes) p = VK_NULL_HANDLE;
	m_layout = VK_NULL_HANDLE;
	m_dev = vk::Device{};
	m_ctx = nullptr;
}

void GpuParticles::destroy(Sim& s)
{
	s.state.destroy(m_dev);
	s.grid.destroy(m_dev);
	s.instances.destroy(m_dev);
	for (vk::Buffer& b : s.data) b.destroy(m_dev);
	if (s.pool) vkDestroyDescriptorPool(m_dev.device, s.pool, nullptr);
	s.pool = VK_NULL_HANDLE;
}

void GpuParticles::beginFrame()
{
	++m_frameNumber;
	std::erase_if(m_sims, [&](const std::unique_ptr<Sim>& s) {
		if (!s->stream.expired() || m_frameNumber - s->usedAt < kKeepFrames) return false;
		destroy(*s);
		return true;
	});
}

GpuParticles::Sim* GpuParticles::simFor(const std::shared_ptr<SolverStream>& stream, uint32_t capacity)
{
	Sim* spare = nullptr;
	for (auto& s : m_sims) {
		if (s->stream.lock() == stream) return s.get();
		if (s->stream.expired() && s->capacity == capacity && s->usedAt != m_frameNumber) spare = s.get();
	}
	// Some other renderer has the particles so far.
	if (stream->started) return nullptr;
	if (spare) {
		spare->stream = stream;
		spare->slots = 0;
		spare->fresh = true;
		return spare;
	}

	auto s = std::make_unique<Sim>();
	s->stream = stream;
	s->capacity = capacity;
	const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	bool ok = s->state.create(m_dev, capacity * kStateFields * sizeof(glm::vec4), usage, false)
		&& s->grid.create(m_dev, (kGridWords + capacity * kGridWordsPerSlot) * sizeof(uint32_t), usage, false)
		// twice: the solid ones and the rest
		&& s->instances.create(m_dev, VkDeviceSize(capacity) * 2 * kInstanceSize, usage | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, false);

	const VkDescriptorPoolSize size{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 * vk::Context::kFramesInFlight };
	VkDescriptorPoolCreateInfo pci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	pci.maxSets = vk::Context::kFramesInFlight;
	pci.poolSizeCount = 1;
	pci.pPoolSizes = &size;
	ok = ok && vkCreateDescriptorPool(m_dev.device, &pci, nullptr, &s->pool) == VK_SUCCESS;
	VkDescriptorSetLayout layouts[vk::Context::kFramesInFlight];
	std::fill(std::begin(layouts), std::end(layouts), m_fx->setLayout(0));
	VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	ai.descriptorPool = s->pool;
	ai.descriptorSetCount = vk::Context::kFramesInFlight;
	ai.pSetLayouts = layouts;
	ok = ok && vkAllocateDescriptorSets(m_dev.device, &ai, s->sets) == VK_SUCCESS;
	if (!ok) {
		destroy(*s);
		return nullptr;
	}
	m_sims.push_back(std::move(s));
	return m_sims.back().get();
}

/// Copies m_data into this frame's buffer. The frame before last, which read
/// it, is finished.
bool GpuParticles::upload(Sim& s)
{
	const uint32_t f = m_ctx->frameIndex();
	const size_t bytes = m_data.size() * sizeof(glm::uvec4);
	if (!s.data[f] || s.dataCapacity[f] < bytes) {
		const size_t capacity = std::bit_ceil(std::max<size_t>(bytes, 16384));
		s.dataCapacity[f] = 0;
		if (!s.data[f].create(m_dev, capacity, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true))
			return false;
		s.dataCapacity[f] = capacity;
		const VkBuffer buffers[4] = { s.state.buffer, s.grid.buffer, s.data[f].buffer, s.instances.buffer };
		VkDescriptorBufferInfo info[4]{};
		VkWriteDescriptorSet w[4]{};
		for (uint32_t i = 0; i < 4; ++i) {
			info[i] = { buffers[i], 0, VK_WHOLE_SIZE };
			w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			w[i].dstSet = s.sets[f];
			w[i].dstBinding = i;
			w[i].descriptorCount = 1;
			w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			w[i].pBufferInfo = &info[i];
		}
		vkUpdateDescriptorSets(m_dev.device, 4, w, 0, nullptr);
	}
	std::memcpy(s.data[f].mapped, m_data.data(), bytes);
	return true;
}

// The blocks of `data`, as sim.slang reads them.

uint32_t GpuParticles::writeCurves(const EmitterParams& e)
{
	const uint32_t at = uint32_t(m_data.size());
	for (uint32_t i = 0; i < kCurveSamples; ++i) {
		const float t = float(i) / float(kCurveSamples - 1);
		m_data.push_back(bits(glm::vec4(e.colorOverLife.eval(t))));
		m_data.push_back(bits(glm::vec4(e.sizeOverLife.eval(t), e.erosionOverLife.eval(t), e.spinOverLife.eval(t), 0.f)));
	}
	return at;
}

uint32_t GpuParticles::writeStep(const EmitterParams& e, const SolverStep& now, uint32_t curves)
{
	const ParticlePhysics& ph = e.physics;
	const bool fluid = e.simulation == ParticleSimulation::Fluid;
	const float share = 1.f / float(substepsOf(e)), h = kParticleStep * share;
	const std::vector<ForceField>& forces = now.environment.forces;
	const size_t colliders = e.collide ? now.environment.colliders.size() : 0;

	const uint32_t at = uint32_t(m_data.size());
	m_data.push_back(bits(now.gravity, now.time));
	m_data.push_back(bits(glm::vec4(now.turbulence, std::exp(-std::max(0.f, now.drag) * h), h, e.forceScale)));
	m_data.push_back(bits(glm::vec4(ph.radius, ph.radius * (fluid ? solver::kFluidReach : solver::kDynamicReach),
		ph.friction, ph.bounce)));
	m_data.push_back(bits(glm::vec4(1.f - std::pow(1.f - std::clamp(ph.viscosity, 0.f, 0.999f), share), ph.cohesion, share,
		solver::kPressureGain * glm::length(now.gravity) * h)));
	m_data.push_back({ uint32_t(forces.size()), uint32_t(colliders), uint32_t(now.spawns.size()), fluid ? 1u : 0u });
	m_data.push_back({ curves, bits(kParticleStep), 0u, 0u });
	for (const ForceField& f : forces) {
		m_data.push_back(bits(f.pos, f.strength));
		m_data.push_back(bits(f.axis, f.radius));
		m_data.push_back({ uint32_t(f.kind), uint32_t(f.falloff), bits(f.absorbRadius), 0u });
	}
	for (size_t i = 0; i < colliders; ++i) {
		const CollisionShape& c = now.environment.colliders[i];
		const glm::mat4 rows = glm::transpose(c.toLocal);
		for (int r = 0; r < 3; ++r) m_data.push_back(bits(rows[r]));
		m_data.push_back(bits(c.half, c.radius));
		m_data.push_back({ uint32_t(c.shape) | (c.inside ? 0x100u : 0u), bits(c.bounce), bits(c.friction), bits(c.lifeLoss) });
	}
	for (const Particle& p : now.spawns) {
		m_data.push_back(bits(p.pos, p.age));
		m_data.push_back(bits(p.vel, p.life));
		m_data.push_back(bits(glm::vec4(p.sizeScale, p.rotation, p.spin, 0.f)));
		m_data.push_back({ p.slot, p.id, 0u, 0u });
	}
	return at;
}

uint32_t GpuParticles::writeLook(const StreamedParticles& p, const Look& look, uint32_t curves)
{
	const EmitterParams& e = p.emitter;
	const uint32_t at = uint32_t(m_data.size());
	const glm::mat4 rows = glm::transpose(p.world);
	for (int r = 0; r < 3; ++r) m_data.push_back(bits(rows[r]));
	glm::uvec4 up = bits(look.up, 0.f);
	up.w = uint32_t(e.orient);
	m_data.push_back(up);
	const uint32_t tiles = uint32_t(std::clamp(e.tilesX, 1, 64) * std::clamp(e.tilesY, 1, 64));
	const bool sorted = look.sorted || look.split;
	m_data.push_back({ tiles, uint32_t(e.flipMode), bits(e.flipFps),
		(look.mesh ? kLookMesh : 0u) | (sorted ? kLookSorted : 0u) | (look.split ? kLookSplit : 0u) });
	glm::uvec4 eye = bits(look.eye, 0.f);
	eye.w = curves;
	m_data.push_back(eye);
	return at;
}

void GpuParticles::dispatch(VkCommandBuffer cmd, const Sim& s, Pass pass, uint32_t groups, uint32_t slots, uint32_t data,
	uint32_t arg) const
{
	if (groups == 0) return;
	const SimPush push{ s.capacity, slots, data, arg };
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipes[pass]);
	vkCmdPushConstants(cmd, m_layout, m_pushStages, 0, sizeof(push), &push);
	vkCmdDispatch(cmd, groups, 1, 1);
	barrier(cmd);
}

namespace {
	uint32_t groupsOf(uint32_t n) { return (n + 63u) / 64u; }
}

/// From how many slots each cell has to its slots in order.
void GpuParticles::order(VkCommandBuffer cmd, const Sim& s, uint32_t slots, uint32_t data) const
{
	dispatch(cmd, s, SumBlocks, groupsOf(kGridBlocks), slots, data);
	dispatch(cmd, s, PlaceBlocks, 1, slots, data);
	dispatch(cmd, s, PlaceCells, groupsOf(kGridBlocks), slots, data);
	dispatch(cmd, s, Scatter, groupsOf(slots), slots, data);
	dispatch(cmd, s, SortCells, groupsOf(solver::kGridCells), slots, data);
}

void GpuParticles::step(VkCommandBuffer cmd, const Sim& s, const EmitterParams& e, const SolverStep& now, uint32_t data) const
{
	const uint32_t slots = now.slots, groups = groupsOf(slots);
	const int substeps = substepsOf(e), iterations = iterationsOf(e);
	for (int sub = 0; sub < substeps; ++sub) {
		dispatch(cmd, s, Clear, groupsOf(solver::kGridCells), slots, data);
		dispatch(cmd, s, Predict, groups, slots, data, sub == 0);
		order(cmd, s, slots, data);
		for (int k = 0; k < iterations; ++k) {
			if (e.simulation == ParticleSimulation::Fluid) {
				dispatch(cmd, s, Density, groups, slots, data);
				dispatch(cmd, s, Spread, groups, slots, data);
			} else {
				dispatch(cmd, s, Contacts, groups, slots, data);
			}
			dispatch(cmd, s, Apply, groups, slots, data);
		}
		dispatch(cmd, s, Speed, groups, slots, data);
		dispatch(cmd, s, Touch, groups, slots, data);
		dispatch(cmd, s, Settle, groups, slots, data, sub == substeps - 1);
	}
	dispatch(cmd, s, Spawn, groupsOf(uint32_t(now.spawns.size())), slots, data);
}

GpuParticles::Drawn GpuParticles::run(VkCommandBuffer cmd, const StreamedParticles& p, const Look& look)
{
	Drawn drawn;
	if (!m_layout || !p.stream) return drawn;
	const EmitterParams& e = p.emitter;
	SolverStream& stream = *p.stream;
	uint32_t slots = 1;
	for (const SolverStep& st : stream.steps) slots = std::max(slots, st.slots);
	Sim* s = simFor(p.stream, std::max<uint32_t>(slots, uint32_t(e.particleCap())));
	// Not ours, or the emitter outgrew the memory it began with.
	if (!s || slots > s->capacity) {
		stream.steps.clear();
		stream.restart = true;
		return drawn;
	}
	s->usedAt = m_frameNumber;

	auto begin = [&](VkCommandBuffer c) {
		barrier(c);
		if (s->fresh) {
			// no age and no life: every slot is dead
			vkCmdFillBuffer(c, s->state.buffer, 0, VK_WHOLE_SIZE, 0);
			vkCmdFillBuffer(c, s->grid.buffer, 0, VK_WHOLE_SIZE, 0);
			barrier(c);
			s->fresh = false;
		}
		vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &s->sets[m_ctx->frameIndex()], 0, nullptr);
	};

	const int perStep = substepsOf(e) * (10 + 3 * iterationsOf(e)) + 1;
	const size_t atOnce = size_t(std::max(1, kMaxDispatches / perStep));
	uint32_t lookBlock = 0;
	std::vector<uint32_t> blocks;
	for (size_t done = 0;;) {
		m_data.clear();
		blocks.clear();
		const uint32_t curves = writeCurves(e);
		size_t end = done;
		while (end < stream.steps.size() && end - done < atOnce && m_data.size() * sizeof(glm::uvec4) < kMaxData)
			blocks.push_back(writeStep(e, stream.steps[end++], curves));
		const bool last = end == stream.steps.size();
		if (last) lookBlock = writeLook(p, look, curves);
		// submitNow() waited for the ones before, so the buffer is free again
		if (!upload(*s)) {
			stream.steps.clear();
			stream.restart = true;
			return drawn;
		}
		auto take = [&](VkCommandBuffer c) {
			begin(c);
			for (size_t i = done; i < end; ++i)
				if (stream.steps[i].slots > 0) step(c, *s, e, stream.steps[i], blocks[i - done]);
		};
		if (last) {
			take(cmd);
			break;
		}
		vk::submitNow(m_dev, take);
		done = end;
	}
	if (!stream.steps.empty()) {
		s->slots = stream.steps.back().slots;
		stream.started = true;
		stream.steps.clear();
	}
	if (s->slots == 0) return drawn;

	if (look.sorted || look.split) {
		dispatch(cmd, *s, Clear, groupsOf(solver::kGridCells), s->slots, lookBlock);
		dispatch(cmd, *s, File, groupsOf(s->slots), s->slots, lookBlock);
		order(cmd, *s, s->slots, lookBlock);
	}
	dispatch(cmd, *s, Looks, groupsOf(s->slots), s->slots, lookBlock);

	VkMemoryBarrier b{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	b.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);

	drawn.instances = s->instances.buffer;
	drawn.count = s->slots;
	drawn.rest = look.split ? s->capacity : 0;
	return drawn;
}

} // namespace fx
