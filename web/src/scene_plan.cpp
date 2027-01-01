#include "scene_plan.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace fx::web {

namespace {

using fx::BlendMode;

// As the native vsd backend (fxforge's vsd_viewport_renderer.cpp).
const glm::vec3 kLightDir = glm::normalize(glm::vec3(0.4f, 1.f, 0.6f));
constexpr float kLightDistance = 14.f;
const glm::vec3 kLightColor(1.f, 0.96f, 0.9f);
constexpr float kLightIntensity = 2.6f;
const glm::vec3 kAmbientColor(0.42f, 0.52f, 0.72f);	// vsd's default
constexpr float kAmbientIntensity = 0.35f;
constexpr float kFogDensity = 0.0016f;

glm::vec3 toLinear(const glm::vec3& c)
{
	return glm::pow(glm::max(c, glm::vec3(0.f)), glm::vec3(2.2f));
}

glm::vec3 untonemapped(const glm::vec3& c)
{
	const glm::vec3 l = glm::min(toLinear(c), glm::vec3(0.95f));
	return l / (glm::vec3(1.f) - l);
}

bool writesDepth(BlendMode blend)
{
	return blend == BlendMode::Cutout;
}

template <class T>
uint32_t addPush(ScenePlan& plan, const T& block)
{
	PushBlock p{};
	std::memcpy(p.data(), &block, sizeof(T));
	plan.pushes.push_back(p);
	return uint32_t(plan.pushes.size() - 1);
}

// fx.slang's DECAL_ flags
constexpr int kDecalLit = 8, kDecalRelief = 16, kDecalSurface = 32, kDecalGlow = 64;

std::shared_ptr<const fx::Model> unitSquare()
{
	auto m = std::make_shared<fx::Model>();
	m->path = "<decal ground>";
	for (const glm::vec2 c : { glm::vec2(-0.5f, -0.5f), glm::vec2(0.5f, -0.5f), glm::vec2(0.5f, 0.5f), glm::vec2(-0.5f, 0.5f) }) {
		fx::ModelVertex v;
		v.pos = glm::vec3(c.x, 0.f, c.y);
		v.normal = glm::vec3(0.f, 1.f, 0.f);
		m->vertices.push_back(v);
	}
	m->indices = { 0, 1, 2, 0, 2, 3 };
	return m;
}

struct MeshCmd {
	const fx::Model* model;
	const fx::ModelPrimitive* prim;
	MeshPush push;
	int image;
	bool body;		///< vsd's: lit by the body shader
	bool opaque;
	BlendMode blend;
	float depth;
};

} // namespace

bool ScenePlanner::opaqueImage(const std::shared_ptr<const fx::Model>& m, int image)
{
	const auto key = std::make_pair(m.get(), image);
	auto it = m_opaqueImages.find(key);
	if (it != m_opaqueImages.end() && !it->second.first.expired()) return it->second.second;
	bool opaque = true;
	if (image < int(m->images.size())) {
		const std::vector<uint8_t>& rgba = m->images[size_t(image)].rgba;
		for (size_t i = 3; i < rgba.size(); i += 4)
			if (rgba[i] < 255) {
				opaque = false;
				break;
			}
	}
	m_opaqueImages[key] = { m, opaque };
	return opaque;
}

// fxforge's VsdViewportRenderer::drawnByVsd, without glass (drawn here as
// Renderer3D draws it: see-through by its glass amount).
bool ScenePlanner::drawnByVsd(const fx::MeshDraw& md, const fx::MeshNodeDraw& nd)
{
	if (!md.model || md.unlit || md.emissive > 0.f || md.glass > 0.f || md.blend != BlendMode::Alpha || md.tint.a < 0.999f)
		return false;
	const fx::Model& m = *md.model;
	if (nd.mesh < 0 || nd.mesh >= int(m.meshes.size()) || nd.jointOffset >= 0) return false;
	const fx::ModelMesh& mesh = m.meshes[size_t(nd.mesh)];
	if (mesh.primitives.empty()) return false;
	for (const fx::ModelPrimitive& p : mesh.primitives) {
		if (p.skinned || p.indexCount < 3) return false;
		if (p.material >= 0 && p.material < int(m.materials.size())) {
			const fx::ModelMaterial& mat = m.materials[size_t(p.material)];
			if (mat.doubleSided || mat.blend || mat.baseColor.a < 0.999f || glm::any(glm::greaterThan(mat.emissive, glm::vec3(0.f))))
				return false;
			if (mat.baseColorImage >= 0 && !opaqueImage(md.model, mat.baseColorImage)) return false;
		}
	}
	return true;
}

FluidUBO ScenePlan::fluidUniforms(glm::uvec2 size, glm::uvec2 corner, glm::uvec2 frame, bool rowsUp) const
{
	glm::mat4 p = proj;
	if (rowsUp) p[1][1] = -p[1][1];
	FluidUBO u;
	u.frame = fx::fluid::frameFor(view, p, glm::vec3(camera.lightDir), background, true, size.x, size.y);
	u.backdrop = glm::vec4(glm::vec2(corner) / glm::vec2(frame), glm::vec2(size) / glm::vec2(frame));
	return u;
}

// Renderer3D::prepareDecals and the decal part of its record().
void ScenePlanner::planDecals(const SceneFrame& frame, const std::vector<size_t>& solids, ScenePlan& out)
{
	const float half = frame.ground ? frame.ground->boundsMax.x : 1e6f;
	const bool aboveGround = out.camera.camPos.y > 0.f;
	for (const fx::DecalDraw& d : frame.list->decals) {
		const float det = glm::determinant(glm::mat3(d.world));
		if (d.color.a <= 0.002f || !std::isfinite(det) || std::abs(det) < 1e-12f) continue;

		const bool glows = !d.glowMap.empty() && d.glow > 0.f;
		// paint with a glow covers by its alpha and adds the glow in full
		const BlendMode blend = glows && d.blend == BlendMode::Alpha ? BlendMode::Premultiplied : d.blend;
		const int flags = (d.lit ? kDecalLit : 0) | (d.reliefMap.empty() ? 0 : kDecalRelief)
			| (d.surfaceMap.empty() ? 0 : kDecalSurface) | (glows ? kDecalGlow : 0);
		const glm::mat4 rows = glm::transpose(glm::inverse(d.world));
		const int tilesX = std::max(d.tilesX, 1), tilesY = std::max(d.tilesY, 1);
		const int tile = int(d.frame + 0.5f) % (tilesX * tilesY);
		DecalBlock b;
		b.rows[0] = rows[0];
		b.rows[1] = rows[1];
		b.rows[2] = rows[2];
		b.color = d.color;
		b.params = glm::vec4(float(int(blend) + flags), d.erosion, d.softEdge, std::cos(glm::radians(d.maxSlope)));
		b.tile = glm::vec4(float(tile % tilesX) / float(tilesX), float(tile / tilesX) / float(tilesY), 1.f / float(tilesX),
			1.f / float(tilesY));
		b.surface = glm::vec4(d.relief, d.depth, d.roughness, d.glow);
		out.decals.push_back(b);

		SceneDraw draw{};
		draw.shader = SceneDraw::Shader::Decal;
		draw.blend = int(blend);
		draw.texture = &d.texture;
		draw.decal = &d;
		draw.decalBlock = uint32_t(out.decals.size() - 1);

		// the box's extent in the world, cut to the ground's
		const glm::vec3 centre(d.world[3]);
		const glm::vec3 reach = 0.5f * (glm::abs(glm::vec3(d.world[0])) + glm::abs(glm::vec3(d.world[1])) + glm::abs(glm::vec3(d.world[2])));
		const glm::vec3 mn = centre - reach, mx = centre + reach;
		const float x0 = std::max(mn.x, -half), x1 = std::min(mx.x, half);
		const float z0 = std::max(mn.z, -half), z1 = std::min(mx.z, half);
		if (aboveGround && mn.y <= 0.f && mx.y >= 0.f && x0 < x1 && z0 < z1) {
			if (!m_square) m_square = unitSquare();
			if (std::find(out.models.begin(), out.models.end(), m_square) == out.models.end()) out.models.push_back(m_square);
			const glm::mat4 ground = glm::translate(glm::mat4(1.f), glm::vec3((x0 + x1) * 0.5f, 0.f, (z0 + z1) * 0.5f))
				* glm::scale(glm::mat4(1.f), glm::vec3(x1 - x0, 1.f, z1 - z0));
			SceneDraw g = draw;
			g.model = m_square.get();
			g.push = addPush(out, MeshPush{ ground, glm::vec4(1.f), glm::vec4(0.f), glm::ivec4(-1, 0, 0, 0) });
			g.count = uint32_t(m_square->indices.size());
			out.draws.push_back(g);
		}
		if (!d.meshes) continue;
		for (const size_t i : solids) {
			const SceneDraw& on = out.draws[i];
			SceneDraw g = draw;
			g.model = on.model;
			g.push = on.push;	// its place and joints; the decal's shader reads no more of it
			g.first = on.first;
			g.count = on.count;
			g.baseVertex = on.baseVertex;
			out.draws.push_back(g);
		}
	}
}

void ScenePlanner::plan(const SceneFrame& frame, ScenePlan& out, bool surfaces)
{
	const fx::RenderList& list = *frame.list;
	const fx::OrbitCamera& cam = *frame.camera;
	out.draws.clear();
	out.pushes.clear();
	out.decals.clear();
	out.instances.clear();
	out.models.clear();
	out.surface.clear();
	out.surfaceDrawIndex = SIZE_MAX;
	for (auto it = m_opaqueImages.begin(); it != m_opaqueImages.end();)
		it = it->second.first.expired() ? m_opaqueImages.erase(it) : std::next(it);

	auto useModel = [&](const std::shared_ptr<const fx::Model>& m) {
		if (std::find(out.models.begin(), out.models.end(), m) == out.models.end()) out.models.push_back(m);
	};

	// camera: fxforge's projection flips Y for Vulkan; clip space here is
	// y-up, as OpenGL's, so it flips back
	const float aspect = frame.aspect();
	const glm::mat4 view = cam.view();
	out.view = view;
	out.proj = cam.projection(aspect);
	out.background = frame.background;
	const glm::mat4 flip = glm::scale(glm::mat4(1.f), glm::vec3(1.f, -1.f, 1.f));
	CameraUBO& ubo = out.camera;
	ubo.viewProj = flip * out.proj * view;
	const glm::vec3 eye = cam.position();
	ubo.camPos = glm::vec4(eye, 1.f);
	ubo.camRight = glm::vec4(view[0][0], view[1][0], view[2][0], 0.f);
	ubo.camUp = glm::vec4(view[0][1], view[1][1], view[2][1], 0.f);
	ubo.lightDir = glm::vec4(kLightDir, 0.f);
	ubo.lightPos = glm::vec4(cam.target + kLightDir * kLightDistance, kLightIntensity);
	ubo.lightColor = glm::vec4(kLightColor, 0.f);
	ubo.ambient = glm::vec4(kAmbientColor, kAmbientIntensity);
	ubo.fog = glm::vec4(untonemapped(frame.background), kFogDensity);
	ubo.sky = glm::vec4(frame.background, frame.glow.on() ? 1.f : 0.f);
	ubo.lights = fx::lightBlock(list.lights);

	// meshes
	std::vector<MeshCmd> meshes;
	for (const fx::MeshDraw& md : list.meshes) {
		if (!drawable(md.model.get())) continue;
		useModel(md.model);
		const fx::Model& m = *md.model;
		for (const fx::MeshNodeDraw& nd : md.nodes) {
			if (nd.mesh < 0 || nd.mesh >= int(m.meshes.size())) continue;
			const bool body = drawnByVsd(md, nd);
			for (const fx::ModelPrimitive& p : m.meshes[size_t(nd.mesh)].primitives) {
				MeshCmd c{};
				c.model = &m;
				c.prim = &p;
				const fx::ModelMaterial* mat = p.material >= 0 && p.material < int(m.materials.size()) ? &m.materials[size_t(p.material)] : nullptr;
				const glm::vec4 base = mat ? mat->baseColor : glm::vec4(1.f);
				glm::vec4 color = base * md.tint;
				if (md.blend == BlendMode::Alpha) color.a *= 1.f - md.glass;
				const glm::vec3 emissive = (mat ? mat->emissive : glm::vec3(0.f)) + glm::vec3(color) * md.emissive;
				const int jointOffset = p.skinned && nd.jointOffset >= 0 && nd.jointCount > 0 ? nd.jointOffset : -1;
				// vsd's material colour: the glTF base (linear) times the tint (picked on screen)
				if (body) color = glm::vec4(glm::vec3(base) * toLinear(glm::vec3(md.tint)), 1.f);
				c.push = { nd.world, color, glm::vec4(emissive * md.tint.a, md.unlit ? 1.f : 0.f),
					glm::ivec4(jointOffset, int(md.blend), jointOffset >= 0 ? nd.jointCount : 0, 0) };
				c.body = body;
				c.blend = md.blend;
				c.opaque = body || md.blend == BlendMode::Cutout
					|| (md.blend == BlendMode::Alpha && color.a >= 0.999f && !(mat && mat->blend));
				c.image = mat && mat->baseColorImage >= 0 && mat->baseColorImage < int(m.images.size()) ? mat->baseColorImage : -1;
				c.depth = (ubo.viewProj * nd.world * glm::vec4((m.boundsMin + m.boundsMax) * 0.5f, 1.f)).w;
				meshes.push_back(c);
			}
		}
	}
	// vsd's meshes, then opaque, then transparent back to front
	std::stable_sort(meshes.begin(), meshes.end(), [](const MeshCmd& a, const MeshCmd& b) {
		if (a.body != b.body) return a.body;
		if (a.opaque != b.opaque) return a.opaque;
		if (!a.opaque) return a.depth > b.depth;
		return false;
	});
	out.lineDrawIndex = 0;
	std::vector<size_t> solids;	// what decals lie on
	bool decalsPlanned = false;
	for (const MeshCmd& c : meshes) {
		if (!c.opaque && !decalsPlanned) {
			planDecals(frame, solids, out);
			decalsPlanned = true;
		}
		// a cutout's holes would catch a decal in mid-air
		if (c.opaque && c.blend != BlendMode::Cutout && c.model != frame.ground) solids.push_back(out.draws.size());
		SceneDraw d{};
		if (c.body) {
			d.shader = SceneDraw::Shader::Body;
			d.blend = -1;
			d.depthWrite = true;
		} else if (c.opaque && c.blend != BlendMode::Cutout) {
			d.shader = SceneDraw::Shader::Mesh;
			d.blend = -1;
			d.depthWrite = true;
		} else {
			d.shader = SceneDraw::Shader::Mesh;
			d.blend = int(c.blend);
			d.depthWrite = writesDepth(c.blend);
		}
		d.model = c.model;
		d.image = c.image;
		d.push = addPush(out, c.push);
		d.first = c.prim->firstIndex;
		d.count = c.prim->indexCount;
		d.baseVertex = c.prim->vertexOffset;
		d.instances = 1;
		out.draws.push_back(d);
		if (c.body) out.lineDrawIndex = out.draws.size();
	}
	if (!decalsPlanned) planDecals(frame, solids, out);

	// particles
	std::vector<ParticleInstance>& inst = out.instances;
	inst.reserve(list.particles.size());
	std::vector<uint32_t> order;
	std::vector<float> depth;
	std::vector<glm::mat4> globals;
	for (const fx::ParticleBatch& b : list.batches) {
		if (b.count == 0 || b.first + b.count > list.particles.size()) continue;
		order.resize(b.count);
		std::iota(order.begin(), order.end(), uint32_t(b.first));
		const bool meshed = drawable(b.mesh.get());
		const bool surface = surfaces && b.surface && !meshed;
		// a surface adds its particles up: any order will do
		if (!surface && !b.ribbon && (b.blend == BlendMode::Alpha || b.blend == BlendMode::Premultiplied)) {
			depth.resize(list.particles.size());
			for (uint32_t i : order) depth[i] = glm::dot(list.particles[i].pos - eye, list.particles[i].pos - eye);
			std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t c) { return depth[a] > depth[c]; });
		}
		ParticlePush pp{};
		pp.tint = b.tint;
		pp.params = glm::vec4(b.stretch, float(int(b.blend)), float(b.ribbon ? int(b.blade) : int(b.orient)),
			float(int(b.shading)));
		pp.up = glm::vec4(b.up, b.emissive);
		pp.atlas = glm::vec4(float(std::max(b.tilesX, 1)), float(std::max(b.tilesY, 1)), b.softEdge, 0.f);
		const uint32_t start = uint32_t(inst.size());
		auto write = [&](uint32_t i) {
			const fx::ParticleVisual& v = list.particles[i];
			glm::vec4 turn(v.vel, v.rotation);
			if (meshed) {
				const glm::quat q = fx::meshParticleRotation(b.orient, v.vel, v.rotation, v.id, b.up);
				turn = glm::vec4(q.x, q.y, q.z, q.w);
			}
			inst.push_back({ glm::vec4(v.pos, v.size), v.color, turn, glm::vec4(v.frame, v.erosion, fx::particleRandom(v.id), 0.f) });
		};

		if (surface) {
			for (uint32_t i : order) write(i);
			if (out.surface.empty()) out.surfaceDrawIndex = out.draws.size();
			out.surface.push_back({ b.tint, b.stretch, b.emissive, b.smoothing, start, b.count });
			continue;
		}
		if (!meshed) {
			for (uint32_t i : order) write(i);
			SceneDraw d{};
			d.shader = b.ribbon ? SceneDraw::Shader::Ribbons : SceneDraw::Shader::Sprites;
			d.blend = int(b.blend);
			d.depthWrite = writesDepth(b.blend);
			d.texture = &b.texture;
			d.push = addPush(out, pp);
			d.count = 6;
			d.firstInstance = start;
			d.instances = uint32_t(inst.size()) - start - (b.ribbon ? 1 : 0);	// the strips between its points
			out.draws.push_back(d);
			continue;
		}
		useModel(b.mesh);

		// Alpha mesh particles at full alpha go first, writing depth; the
		// fading ones follow, back to front, and only test it.
		const bool split = b.blend == BlendMode::Alpha && b.shading != fx::ParticleShading::Rim && b.tint.a >= 0.999f;
		auto solid = [&](uint32_t i) { return list.particles[i].color.a >= 0.999f; };
		uint32_t solidCount = 0;
		if (split) {
			for (uint32_t i : order)
				if (solid(i)) write(i);
			solidCount = uint32_t(inst.size()) - start;
		}
		for (uint32_t i : order)
			if (!split || !solid(i)) write(i);
		const uint32_t total = uint32_t(inst.size()) - start;

		const fx::Model& m = *b.mesh;
		m.globals(m.restPose(), globals);
		auto parts = [&](uint32_t first, uint32_t count, bool solidRun) {
			if (!count) return;
			for (size_t n = 0; n < m.nodes.size(); ++n) {
				const fx::ModelNode& node = m.nodes[n];
				if (node.mesh < 0 || size_t(node.mesh) >= m.meshes.size()) continue;
				const glm::mat4 rows = glm::transpose(node.skin >= 0 ? glm::mat4(1.f) : globals[n]);
				for (const fx::ModelPrimitive& p : m.meshes[size_t(node.mesh)].primitives) {
					const fx::ModelMaterial* mat = p.material >= 0 && p.material < int(m.materials.size()) ? &m.materials[size_t(p.material)] : nullptr;
					ParticlePush part = pp;
					part.base = mat ? mat->baseColor : glm::vec4(1.f);
					part.node[0] = rows[0];
					part.node[1] = rows[1];
					part.node[2] = rows[2];
					const bool seeThrough = part.base.a < 0.999f || (mat && mat->blend);
					SceneDraw d{};
					d.shader = SceneDraw::Shader::MeshParticles;
					if (solidRun && !seeThrough) {
						d.blend = int(BlendMode::Alpha);
						d.depthWrite = true;
					} else {
						d.blend = int(b.blend);
						d.depthWrite = writesDepth(b.blend);
					}
					d.model = &m;
					d.image = mat && mat->baseColorImage >= 0 && mat->baseColorImage < int(m.images.size()) ? mat->baseColorImage : -1;
					d.push = addPush(out, part);
					d.first = p.firstIndex;
					d.count = p.indexCount;
					d.baseVertex = p.vertexOffset;
					d.firstInstance = first;
					d.instances = count;
					out.draws.push_back(d);
				}
			}
		};
		parts(start, solidCount, true);
		parts(start + solidCount, total - solidCount, false);
	}
}

} // namespace fx::web
