#include "core/cost.h"

#include <algorithm>
#include <cmath>

namespace fx {

namespace {

// The picture in cells, for counting what lies over what.
constexpr int kCellsX = 96, kCellsY = 54;

struct Coverage {
	std::vector<float> cells = std::vector<float>(size_t(kCellsX) * kCellsY, 0.f);

	/// A square by its middle and half size in -1..1 of each axis. Returns
	/// the share of the picture it covers.
	float add(glm::vec2 middle, glm::vec2 half, float weight)
	{
		const glm::vec2 lo = glm::clamp((middle - half) * 0.5f + 0.5f, 0.f, 1.f), hi = glm::clamp((middle + half) * 0.5f + 0.5f, 0.f, 1.f);
		// also leaves when an edge is no number, as with a particle a broken
		// bake put out of a float's reach: that must not become an index
		if (!(lo.x < hi.x && lo.y < hi.y)) return 0.f;
		const float x0 = lo.x * kCellsX, x1 = hi.x * kCellsX, y0 = lo.y * kCellsY, y1 = hi.y * kCellsY;
		for (int y = int(y0); float(y) < y1; ++y) {
			const float tall = std::min(y1, float(y + 1)) - std::max(y0, float(y));
			for (int x = int(x0); float(x) < x1; ++x)
				cells[size_t(y) * kCellsX + size_t(x)] += weight * tall * (std::min(x1, float(x + 1)) - std::max(x0, float(x)));
		}
		return weight * (hi.x - lo.x) * (hi.y - lo.y);
	}
};

size_t trianglesOf(const Model& model, int mesh)
{
	size_t n = 0;
	if (mesh >= 0 && size_t(mesh) < model.meshes.size())
		for (const ModelPrimitive& p : model.meshes[size_t(mesh)].primitives) n += p.indexCount / 3;
	return n;
}

size_t trianglesOf(const Model& model)
{
	size_t n = 0;
	for (const ModelNode& node : model.nodes) n += trianglesOf(model, node.mesh);
	return n;
}

} // namespace

FrameCost frameCost(const RenderList& list, const FillView& view)
{
	FrameCost out;
	Coverage coverage;
	const float focal = 1.f / std::tan(glm::radians(view.fov) * 0.5f);
	const glm::vec2 scale(focal / std::max(view.aspect, 0.01f), focal);

	for (const ParticleBatch& b : list.batches) {
		TrackCost& track = out.tracks[b.trackId];
		if (b.ribbon) {
			// a square for each piece between two points, as large as the piece
			for (size_t i = b.first; i + 1 < b.first + b.count && i + 1 < list.particles.size(); ++i) {
				const ParticleVisual &p = list.particles[i], &q = list.particles[i + 1];
				if (p.frame > 0.5f) continue;
				track.triangles += 2;
				const glm::vec3 at = glm::vec3(view.view * glm::vec4((p.pos + q.pos) * 0.5f, 1.f));
				const float depth = -at.z, area = glm::distance(p.pos, q.pos) * (p.size + q.size) * 0.5f;
				if (depth <= view.nearZ || !(area > 0.f)) continue;
				track.fill += coverage.add(glm::vec2(at) * scale / depth, scale * (std::sqrt(area) * 0.5f / depth), 1.f);
			}
			continue;
		}
		const size_t count = b.streamed ? b.streamed->count : b.count;
		track.particles += count;
		if (b.mesh) {
			track.triangles += count * trianglesOf(*b.mesh);
			continue;
		}
		if (b.streamed) {
			track.fillUnknown = true;
			continue;
		}
		for (size_t i = b.first; i < b.first + b.count && i < list.particles.size(); ++i) {
			const ParticleVisual& p = list.particles[i];
			const glm::vec3 at = glm::vec3(view.view * glm::vec4(p.pos, 1.f));
			const float depth = -at.z;
			if (depth <= view.nearZ || p.size <= 0.f) continue;
			const glm::vec2 middle = glm::vec2(at) * scale / depth, half = scale * (p.size * 0.5f / depth);
			const float speed = glm::length(p.vel);
			const float length = b.orient == ParticleOrient::Velocity ? 1.f + b.stretch * speed : 1.f;
			if (length <= 1.001f) {
				track.fill += coverage.add(middle, half, 1.f);
				continue;
			}
			// a streak: squares along its way, together as large as it is
			const int n = length < 32.f ? int(std::ceil(length)) : 32;
			const glm::vec3 along = glm::mat3(view.view) * (p.vel / speed);
			const glm::vec2 way = glm::vec2(along) * scale * (p.size * 0.5f * (length - 1.f) / depth);
			for (int k = 0; k < n; ++k)
				track.fill += coverage.add(middle + way * (2.f * float(k) / float(n - 1) - 1.f), half, length / float(n));
		}
	}
	for (const MeshDraw& m : list.meshes) {
		TrackCost& track = out.tracks[m.trackId];
		if (m.model)
			for (const MeshNodeDraw& node : m.nodes) track.triangles += trianglesOf(*m.model, node.mesh);
	}
	for (const DecalDraw& d : list.decals) out.tracks[d.trackId];
	for (const LightDraw& l : list.lights) out.tracks[l.trackId];

	for (const auto& [id, track] : out.tracks) {
		out.fill += track.fill;
		out.triangles += track.triangles;
	}
	out.overdraw = *std::max_element(coverage.cells.begin(), coverage.cells.end());
	return out;
}

void AssetCost::texture(const std::shared_ptr<const ModelImage>& image)
{
	if (image && m_seen.insert(image).second) m_textureBytes += size_t(image->width) * size_t(image->height) * 4;
}

void AssetCost::model(const std::shared_ptr<const Model>& model)
{
	if (!model || !m_seen.insert(model).second) return;
	m_modelBytes += model->vertices.size() * sizeof(ModelVertex) + model->indices.size() * sizeof(uint32_t);
	for (const ModelImage& image : model->images) m_textureBytes += size_t(image.width) * size_t(image.height) * 4;
}

void AssetCost::add(const RenderList& list, AssetCache& assets)
{
	auto named = [&](const std::string& name) {
		if (m_names.insert(name).second) texture(assets.texture(name));
	};
	for (const ParticleBatch& b : list.batches) {
		if (b.mesh) model(b.mesh);
		else named(b.texture);
	}
	for (const DecalDraw& d : list.decals)
		for (const std::string* map : { &d.texture, &d.reliefMap, &d.surfaceMap, &d.glowMap })
			if (!map->empty()) named(*map);
	for (const MeshDraw& m : list.meshes) model(m.model);
}

} // namespace fx
