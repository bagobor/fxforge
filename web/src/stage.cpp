#include "stage.h"

namespace fx::web {

namespace {
constexpr float kGroundHalf = 10.f;	///< as fxforge's vsd backend
}

std::shared_ptr<const fx::Model> groundModel()
{
	constexpr float h = kGroundHalf;
	auto m = std::make_shared<fx::Model>();
	m->path = "<ground>";
	for (const glm::vec2 c : { glm::vec2(-h, -h), glm::vec2(h, -h), glm::vec2(h, h), glm::vec2(-h, h) }) {
		fx::ModelVertex v;
		v.pos = glm::vec3(c.x, 0.f, c.y);
		v.uv = (c / h + 1.f) * 0.5f;
		m->vertices.push_back(v);
	}
	m->indices = { 0, 2, 1, 0, 3, 2 };	// counter-clockwise from above
	fx::ModelMaterial mat;
	mat.name = "ground";
	mat.baseColor = glm::vec4(0.03f, 0.03f, 0.03f, 1.f);
	m->materials.push_back(mat);
	fx::ModelPrimitive prim;
	prim.indexCount = 6;
	prim.material = 0;
	m->meshes.push_back({ "ground", { prim } });
	fx::ModelNode node;
	node.name = "ground";
	node.mesh = 0;
	m->nodes.push_back(node);
	m->roots = { 0 };
	m->boundsMin = glm::vec3(-h, 0.f, -h);
	m->boundsMax = glm::vec3(h, 0.f, h);
	return m;
}

void addGround(fx::RenderList& list, const std::shared_ptr<const fx::Model>& ground)
{
	fx::MeshDraw d;
	d.model = ground;
	d.nodes.push_back({ .node = 0, .mesh = 0 });
	list.meshes.insert(list.meshes.begin(), std::move(d));
}

void addGrid(std::vector<fx::LineVertex>& out)
{
	constexpr int kHalf = int(kGroundHalf);
	// a hair above the ground, so its depth does not hide them
	constexpr float y = 0.002f;
	const glm::vec4 line(0.32f, 0.34f, 0.40f, 0.35f), axisX(0.75f, 0.30f, 0.30f, 0.6f), axisZ(0.30f, 0.45f, 0.80f, 0.6f);
	for (int i = -kHalf; i <= kHalf; ++i) {
		const float f = float(i), e = float(kHalf);
		const glm::vec4 cx = i == 0 ? axisX : line, cz = i == 0 ? axisZ : line;
		out.push_back({ { -e, y, f }, cx });
		out.push_back({ { e, y, f }, cx });
		out.push_back({ { f, y, -e }, cz });
		out.push_back({ { f, y, e }, cz });
	}
}

} // namespace fx::web
