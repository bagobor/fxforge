#include "editor/viewport_view.h"


#include "core/properties.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace fx {

namespace {

void addLine(std::vector<LineVertex>& out, const glm::mat4& m, glm::vec3 a, glm::vec3 b, const glm::vec4& c)
{
	out.push_back({ glm::vec3(m * glm::vec4(a, 1.f)), c });
	out.push_back({ glm::vec3(m * glm::vec4(b, 1.f)), c });
}

/// Part of a circle of radius r about `axis` (0 x, 1 y, 2 z), from 0 to `degrees`.
void addArc(std::vector<LineVertex>& out, const glm::mat4& m, glm::vec3 center, float r, int axis, const glm::vec4& c,
	float degrees = 360.f)
{
	degrees = std::clamp(degrees, 0.f, 360.f);
	const int n = std::max(2, int(std::ceil(48.f * degrees / 360.f)));
	auto at = [&](int i) {
		const float a = glm::radians(degrees) * float(i) / float(n);
		const float s = std::sin(a) * r, co = std::cos(a) * r;
		if (axis == 0) return center + glm::vec3(0.f, co, s);
		if (axis == 1) return center + glm::vec3(co, 0.f, s);
		return center + glm::vec3(co, s, 0.f);
	};
	for (int i = 0; i < n; ++i)
		addLine(out, m, at(i), at(i + 1), c);
}

void addCircle(std::vector<LineVertex>& out, const glm::mat4& m, glm::vec3 center, float r, int axis, const glm::vec4& c)
{
	addArc(out, m, center, r, axis, c);
}

void addSphere(std::vector<LineVertex>& out, const glm::mat4& m, float r, const glm::vec4& c)
{
	for (int a = 0; a < 3; ++a) addCircle(out, m, glm::vec3(0.f), r, a, c);
}

void addBox(std::vector<LineVertex>& out, const glm::mat4& m, const glm::vec3& hs, const glm::vec4& c)
{
	for (int i = 0; i < 4; ++i) {
		const float sx = (i & 1) ? 1.f : -1.f, sz = (i & 2) ? 1.f : -1.f;
		addLine(out, m, { sx * hs.x, -hs.y, sz * hs.z }, { sx * hs.x, hs.y, sz * hs.z }, c);
		for (float sy : { -1.f, 1.f }) {
			addLine(out, m, { -hs.x, sy * hs.y, sz * hs.z }, { hs.x, sy * hs.y, sz * hs.z }, c);
			addLine(out, m, { sx * hs.x, sy * hs.y, -hs.z }, { sx * hs.x, sy * hs.y, hs.z }, c);
		}
	}
}

/// A line from a to b with a small head at b.
void addArrow(std::vector<LineVertex>& out, const glm::mat4& m, glm::vec3 a, glm::vec3 b, const glm::vec4& c)
{
	addLine(out, m, a, b, c);
	const glm::vec3 d = b - a;
	const float len = glm::length(d);
	if (len < 1e-5f)
		return;
	const glm::vec3 dir = d / len;
	const glm::vec3 ref = std::abs(dir.y) > 0.9f ? glm::vec3(1.f, 0.f, 0.f) : glm::vec3(0.f, 1.f, 0.f);
	const glm::vec3 side = glm::normalize(glm::cross(dir, ref));
	const glm::vec3 other = glm::cross(dir, side);
	const float h = std::min(len * 0.35f, 0.09f);
	for (const glm::vec3& s : { side, -side, other, -other })
		addLine(out, m, b, b - dir * (h * 1.6f) + s * h, c);
}

void addEmitter(std::vector<LineVertex>& out, const glm::mat4& m, const EmitterParams& e, float local, const glm::vec4& c)
{
	const float radius = std::max(e.radius.eval(local), 0.f);
	const float arc = e.arc.eval(local);
	const glm::vec4 faint = theme::withAlpha(c, c.a * 0.6f);
	auto cross = [&] {
		addLine(out, m, { -0.08f, 0.f, 0.f }, { 0.08f, 0.f, 0.f }, c);
		addLine(out, m, { 0.f, 0.f, -0.08f }, { 0.f, 0.f, 0.08f }, c);
	};
	switch (e.shape) {
	case EmitterShape::Point:
	case EmitterShape::Mesh:	// the model itself is the shape
		cross();
		break;
	case EmitterShape::Sphere:
		addSphere(out, m, radius, c);
		break;
	case EmitterShape::Hemisphere:
		// the rim, and the dome as two half circles over it
		addArc(out, m, glm::vec3(0.f), radius, 1, c, arc);
		addArc(out, m, glm::vec3(0.f), radius, 2, c, 180.f);
		addArc(out, m, glm::vec3(0.f), radius, 0, c, 90.f);
		addArc(out, m * glm::mat4(glm::vec4(1.f, 0.f, 0.f, 0.f), glm::vec4(0.f, 1.f, 0.f, 0.f), glm::vec4(0.f, 0.f, -1.f, 0.f), glm::vec4(0.f, 0.f, 0.f, 1.f)),
			glm::vec3(0.f), radius, 0, c, 90.f);
		break;
	case EmitterShape::Ring:
		addArc(out, m, glm::vec3(0.f), radius, 1, c, arc);
		break;
	case EmitterShape::Cone: {
		addArc(out, m, glm::vec3(0.f), std::max(radius, 0.01f), 1, c, arc);
		// the spread at one unit up
		const float h = 1.f;
		const float top = radius + std::tan(glm::radians(std::clamp(e.coneAngle.eval(local), 0.f, 89.f))) * h;
		addArc(out, m, { 0.f, h, 0.f }, top, 1, faint, arc);
		const int spokes = arc >= 359.f ? 4 : 2;
		for (int i = 0; i < spokes; ++i) {
			const float a = spokes == 4 ? float(i) * glm::half_pi<float>() : glm::radians(arc) * float(i);
			const glm::vec3 d{ std::cos(a), 0.f, std::sin(a) };
			addLine(out, m, d * radius, d * top + glm::vec3(0.f, h, 0.f), faint);
		}
		break;
	}
	case EmitterShape::Box:
		addBox(out, m, glm::max(e.boxSize.eval(local), glm::vec3(0.f)) * 0.5f, c);
		break;
	case EmitterShape::Line: {
		const float half = std::max(e.length, 0.f) * 0.5f;
		addLine(out, m, { -half, 0.f, 0.f }, { half, 0.f, 0.f }, c);
		for (float x : { -half, half })
			addLine(out, m, { x, 0.f, -0.06f }, { x, 0.f, 0.06f }, c);
		break;
	}
	case EmitterShape::Torus: {
		const float tube = std::max(e.tubeRadius, 0.f);
		addArc(out, m, glm::vec3(0.f), radius + tube, 1, c, arc);
		addArc(out, m, glm::vec3(0.f), std::max(radius - tube, 0.f), 1, c, arc);
		// the tube's section, where the arc starts and a quarter turn on
		addCircle(out, m, { radius, 0.f, 0.f }, tube, 2, faint);
		if (arc >= 90.f) addCircle(out, m, { 0.f, 0.f, radius }, tube, 0, faint);
		break;
	}
	}
}

void addForce(std::vector<LineVertex>& out, const glm::mat4& m, const ForceTrackData& f, const glm::vec4& c)
{
	const glm::vec4 faint = theme::withAlpha(c, c.a * 0.5f);
	const float reach = f.radius > 0.f ? f.radius : 1.f;
	if (f.radius > 0.f)
		addSphere(out, m, f.radius, faint);
	switch (f.kind) {
	case ForceKind::Attractor:
	case ForceKind::Repulser: {
		const float outer = std::min(reach, 1.f) * 0.9f, inner = outer * 0.4f;
		for (int axis = 0; axis < 3; ++axis)
			for (float sign : { -1.f, 1.f }) {
				glm::vec3 d(0.f);
				d[axis] = sign;
				if (f.kind == ForceKind::Attractor) addArrow(out, m, d * outer, d * inner, c);
				else addArrow(out, m, d * inner, d * outer, c);
			}
		if (f.absorbRadius > 0.f)
			addSphere(out, m, f.absorbRadius, c);
		break;
	}
	case ForceKind::Vortex: {
		const float r = std::min(reach, 1.f) * 0.7f;
		addLine(out, m, { 0.f, -r, 0.f }, { 0.f, r, 0.f }, c);
		addCircle(out, m, glm::vec3(0.f), r, 1, c);
		// which way it turns, matching ForceField::at
		for (int i = 0; i < 4; ++i) {
			const float a = float(i) * glm::half_pi<float>();
			const glm::vec3 at{ std::cos(a) * r, 0.f, std::sin(a) * r };
			const glm::vec3 tangent = glm::cross(glm::vec3(0.f, 1.f, 0.f), at);
			addArrow(out, m, at, at + tangent * 0.3f, c);
		}
		break;
	}
	case ForceKind::Wind: {
		const float l = std::min(reach, 1.f) * 0.8f;
		for (const glm::vec2& o : { glm::vec2(0.f), glm::vec2(0.25f, 0.f), glm::vec2(-0.25f, 0.f), glm::vec2(0.f, 0.25f), glm::vec2(0.f, -0.25f) })
			addArrow(out, m, { -l * 0.5f, o.x, o.y }, { l * 0.5f, o.x, o.y }, c);
		break;
	}
	}
}

void addCollider(std::vector<LineVertex>& out, const glm::mat4& m, const ColliderTrackData& col, const glm::vec4& c)
{
	const glm::vec4 faint = theme::withAlpha(c, c.a * 0.5f);
	switch (col.shape) {
	case ColliderShape::Plane: {
		// endless; drawn as a patch, with the side particles stay on
		const float h = 1.5f;
		for (int i = -3; i <= 3; ++i) {
			const float o = float(i) * 0.5f;
			const glm::vec4& lc = std::abs(i) == 3 ? c : faint;
			addLine(out, m, { o, 0.f, -h }, { o, 0.f, h }, lc);
			addLine(out, m, { -h, 0.f, o }, { h, 0.f, o }, lc);
		}
		addArrow(out, m, glm::vec3(0.f), { 0.f, 0.4f, 0.f }, c);
		break;
	}
	case ColliderShape::Sphere:
		addSphere(out, m, std::max(col.radius, 0.f), c);
		break;
	case ColliderShape::Box:
		addBox(out, m, glm::max(col.size, glm::vec3(0.f)) * 0.5f, c);
		break;
	}
}

/// A decal's box, and which way it projects.
void addDecal(std::vector<LineVertex>& out, const glm::mat4& m, const DecalTrackData& d, const glm::vec4& c)
{
	const glm::vec3 half = glm::max(d.size, glm::vec3(0.f)) * 0.5f;
	addBox(out, m, half, c);
	addArrow(out, m, { 0.f, half.y, 0.f }, { 0.f, -half.y, 0.f }, theme::withAlpha(c, c.a * 0.6f));
}

/// How far a light reaches: a ball, or a spot's cone.
void addLight(std::vector<LineVertex>& out, const glm::mat4& m, const LightTrackData& l, float local, const glm::vec4& c)
{
	const float range = std::max(l.range.eval(local), 0.f);
	if (l.kind == LightKind::Point) {
		addSphere(out, m, range, c);
		return;
	}
	const float a = glm::radians(glm::clamp(l.cone, 0.f, 89.f));
	const float y = -range * std::cos(a), r = range * std::sin(a);
	constexpr int kSides = 32;
	const auto rim = [&](int i) {
		const float t = glm::two_pi<float>() * float(i) / float(kSides);
		return glm::vec3(m * glm::vec4(r * std::cos(t), y, r * std::sin(t), 1.f));
	};
	const glm::vec3 lamp(m[3]);
	for (int i = 0; i < kSides; ++i) {
		out.push_back({ rim(i), c });
		out.push_back({ rim(i + 1), c });
		if (i % (kSides / 4) == 0) {
			out.push_back({ lamp, c });
			out.push_back({ rim(i), c });
		}
	}
	addArrow(out, m, { 0.f, 0.f, 0.f }, { 0.f, -range, 0.f }, theme::withAlpha(c, c.a * 0.6f));
}

} // namespace

std::vector<LineVertex> ViewportView::gizmos()
{
	std::vector<LineVertex> out;
	const Document& doc = m_app.doc();
	const Track* selected = transformTrack();
	// Forces and colliders are not drawn by the effect, so their outlines
	// always show; an emitter's shape only while its track is selected.
	for (const Track& t : doc.effect.tracks) {
		const bool sel = &t == selected;
		if (!sel && (!t.affector() || !t.enabled))
			continue;
		const float local = t.localTime(m_app.time());
		const glm::mat4 m = t.transform.eval(local);
		const float alpha = sel ? 0.85f : t.contains(m_app.time()) ? 0.4f : 0.15f;
		if (const auto* p = t.as<ParticleTrackData>())
			addEmitter(out, m, p->emitter, local, { 1.f, 0.75f, 0.3f, alpha });
		else if (const auto* b = t.as<BakedParticleTrackData>())
			addEmitter(out, m, b->source, local, { 1.f, 0.75f, 0.3f, alpha });
		else if (const auto* f = t.as<ForceTrackData>())
			addForce(out, m, *f, { 0.45f, 0.8f, 1.f, alpha });
		else if (const auto* c = t.as<ColliderTrackData>())
			addCollider(out, m, *c, { 0.55f, 1.f, 0.6f, alpha });
		else if (const auto* d = t.as<DecalTrackData>())
			addDecal(out, m, *d, { 0.85f, 0.6f, 1.f, alpha });
		else if (const auto* l = t.as<LightTrackData>())
			addLight(out, m, *l, local, { 1.f, 0.9f, 0.45f, alpha });
	}
	return out;
}

// ---- transform gizmo and shape handles ------------------------------------------

namespace {

const char* kButtonLabels[] = { "Move", "Rotate", "Scale", "", "Snap" };
const char* kTransformProps[] = { "track.position", "track.rotation", "track.scale" };

/// The gizmo's centre wins over a shape handle drawn on top of it.
bool isCenter(gizmo::Part p) { return p == gizmo::Part::MoveScreen || p == gizmo::Part::ScaleUniform; }

} // namespace

Track* ViewportView::transformTrack()
{
	Track* t = m_app.doc().track();
	if (!t || t->type() == TrackType::Sound || t->type() == TrackType::Events)
		return nullptr;
	return t;
}

gizmo::Camera ViewportView::gizmoCamera() const
{
	gizmo::Camera c;
	c.view = camera.view();
	c.proj = camera.projection(m_area.w() / std::max(m_area.h(), 1.f));
	c.origin = { m_area.x0, m_area.y0 };
	c.size = { m_area.w(), m_area.h() };
	return c;
}

gizmo::Transform ViewportView::transformOf(Track& t)
{
	// the time the inspector keys at, so gizmo and inspector agree
	const float local = t.localTime(m_app.time());
	return { t.transform.position.eval(local), t.transform.rotation.eval(local), t.transform.scale.eval(local) };
}

void ViewportView::setTransform(const gizmo::Transform& g)
{
	Track* t = transformTrack();
	if (!t)
		return;
	Document& doc = m_app.doc();
	const gizmo::Transform now = transformOf(*t);
	// only the group the drag changes: the others hold their values from
	// the drag's start, which are stale once the playhead moves
	const int i = int(gizmo.activeMode());
	const glm::vec3 values[] = { g.position, g.rotation, g.scale };
	const glm::vec3 current[] = { now.position, now.rotation, now.scale };
	if (values[i] == current[i])
		return;
	if (const Property* p = findProperty(doc.props, kTransformProps[i]))
		setValue(*p, doc.propTime(*p, m_app.time()), glm::vec4(values[i], 0.f));
}

std::vector<ViewportView::ShapeHandle> ViewportView::shapeHandles(Track& t)
{
	std::vector<ShapeHandle> out;
	auto radius = [&](const char* prop, float value) {
		ShapeHandle r;
		r.prop = prop;
		r.param = value;
		out.push_back(r);
	};
	auto box = [&](const char* prop, const glm::vec3& size) {
		for (int i = 0; i < 3; ++i) {
			ShapeHandle b;
			b.prop = prop;
			b.component = i;
			b.dir = glm::vec3(0.f);
			b.dir[i] = 1.f;
			b.param = size[i] * 0.5f;
			b.scale = 2.f;
			out.push_back(b);
		}
	};
	if (const auto* f = t.as<ForceTrackData>()) {
		if (f->radius > 0.f) radius("force.radius", f->radius);
		return out;
	}
	if (const auto* c = t.as<ColliderTrackData>()) {
		if (c->shape == ColliderShape::Sphere) radius("collider.radius", c->radius);
		if (c->shape == ColliderShape::Box) box("collider.size", c->size);
		return out;
	}
	if (const auto* d = t.as<DecalTrackData>()) {
		box("decal.size", d->size);
		return out;
	}
	if (const auto* l = t.as<LightTrackData>()) {
		if (l->kind == LightKind::Point) radius("light.range", l->range.eval(t.localTime(m_app.time())));
		return out;
	}
	// baked tracks play their cache: their source shape is read only here
	const auto* pd = t.as<ParticleTrackData>();
	if (!pd)
		return out;
	const EmitterParams& e = pd->emitter;
	const float local = t.localTime(m_app.time());
	const float r = e.radius.eval(local);
	switch (e.shape) {
	case EmitterShape::Sphere:
	case EmitterShape::Hemisphere:
	case EmitterShape::Ring:
	case EmitterShape::Torus:
	case EmitterShape::Cone:
		radius("emitter.radius", r);
		if (e.shape == EmitterShape::Cone) {
			ShapeHandle a;
			a.prop = "emitter.coneAngle";
			a.origin = { 0.f, 1.f, 0.f };
			a.angle = true;
			a.base = r;
			a.param = r + std::tan(glm::radians(std::clamp(e.coneAngle.eval(local), 0.f, 89.f)));
			out.push_back(a);
		}
		break;
	case EmitterShape::Box:
		box("emitter.boxSize", e.boxSize.eval(local));
		break;
	case EmitterShape::Line: {
		ShapeHandle l;
		l.prop = "emitter.length";
		l.param = e.length * 0.5f;
		l.scale = 2.f;
		out.push_back(l);
		break;
	}
	case EmitterShape::Point:
	case EmitterShape::Mesh:
		break;
	}
	return out;
}

int ViewportView::pickShape(Track& t, glm::vec2 mouse)
{
	const gizmo::Camera cam = gizmoCamera();
	const glm::mat4 m = t.transform.eval(t.localTime(m_app.time()));
	const auto handles = shapeHandles(t);
	int best = -1;
	float bestD = 8.f;
	for (size_t i = 0; i < handles.size(); ++i) {
		const ShapeHandle& h = handles[i];
		glm::vec2 s;
		if (!cam.project(glm::vec3(m * glm::vec4(h.origin + h.dir * h.param, 1.f)), s))
			continue;
		const float d = glm::distance(s, mouse);
		if (d < bestD) {
			bestD = d;
			best = int(i);
		}
	}
	return best;
}

bool ViewportView::dragShape(glm::vec2 mouse, bool snapping)
{
	Track* t = transformTrack();
	if (!t)
		return false;
	Document& doc = m_app.doc();
	const glm::mat4 m = t->transform.eval(t->localTime(m_app.time()));
	glm::vec3 ro, rd;
	gizmoCamera().ray(mouse, ro, rd);
	float s = 0.f;
	if (!gizmo::closestOnLine(ro, rd, glm::vec3(m * glm::vec4(m_shape.origin, 1.f)), glm::mat3(m) * m_shape.dir, s))
		return false;
	const float param = m_shape.param + (s - m_shapeGrab);
	float value = 0.f;
	if (m_shape.angle) {
		value = glm::degrees(std::atan(std::max(param - m_shape.base, 0.f)));
		if (snapping) value = gizmo::snapTo(value, snapSteps.angle);
		value = std::clamp(value, 0.f, 89.f);
	} else {
		value = std::max(param * m_shape.scale, 0.f);
		if (snapping) value = gizmo::snapTo(value, snapSteps.move);
	}
	if (const Property* p = findProperty(doc.props, m_shape.prop))
		setComponent(*p, doc.propTime(*p, m_app.time()), m_shape.component, value);
	return true;
}

std::vector<Box> ViewportView::buttonBoxes() const
{
	std::vector<Box> out;
	float x = m_buttonRow.x0;
	for (int i = 0; i < 5; ++i) {
		if (i == 3 || i == 4) x += 8.f;	// gaps before World/Local and Snap
		out.push_back({ x, m_buttonRow.y0, x + m_buttonW[i], m_buttonRow.y1 });
		x += m_buttonW[i];
	}
	return out;
}

void ViewportView::pressButton(int i)
{
	switch (i) {
	case 0: gizmo.mode = gizmo::Mode::Translate; break;
	case 1: gizmo.mode = gizmo::Mode::Rotate; break;
	case 2: gizmo.mode = gizmo::Mode::Scale; break;
	case 3: gizmo.space = gizmo.space == gizmo::Space::World ? gizmo::Space::Local : gizmo::Space::World; break;
	case 4: snap = !snap; break;
	default: break;
	}
}

// ---- view gizmo ----------------------------------------------------------------

namespace {

constexpr float kViewButtonRadius = 11.f;
// A fired event's label shows this long, then fades out over kEventFade.
constexpr double kEventShown = 1.5;
constexpr double kEventFade = 1.5;

void strokeCircle(Painter& p, glm::vec2 c, float r, const glm::vec4& color, float width = 1.f)
{
	const int n = 16;
	for (int i = 0; i < n; ++i) {
		const float a0 = float(i) / float(n) * glm::two_pi<float>(), a1 = float(i + 1) / float(n) * glm::two_pi<float>();
		p.line(c + glm::vec2(std::cos(a0), std::sin(a0)) * r, c + glm::vec2(std::cos(a1), std::sin(a1)) * r, color, width);
	}
}

/// Four arrows from c, each `l` long.
void fourArrows(Painter& p, glm::vec2 c, float l, const glm::vec4& color)
{
	const float h = 2.5f;
	p.line(c - glm::vec2(l - 1.f, 0.f), c + glm::vec2(l - 1.f, 0.f), color, 1.5f);
	p.line(c - glm::vec2(0.f, l - 1.f), c + glm::vec2(0.f, l - 1.f), color, 1.5f);
	for (glm::vec2 d : { glm::vec2(1.f, 0.f), glm::vec2(-1.f, 0.f), glm::vec2(0.f, 1.f), glm::vec2(0.f, -1.f) }) {
		const glm::vec2 side(-d.y, d.x);
		p.triangle(c + d * (l + 1.f), c + d * (l - h) + side * h, c + d * (l - h) - side * h, color);
	}
}

/// An arrowhead with its tip at `tip`, pointing along unit `d`.
void arrowHead(Painter& p, glm::vec2 tip, glm::vec2 d, float h, const glm::vec4& color)
{
	const glm::vec2 side(-d.y, d.x);
	p.triangle(tip, tip - d * h * 1.3f + side * h, tip - d * h * 1.3f - side * h, color);
}

/// A magnifier (zoom) or four arrows (pan), centred on c, over `bg`.
void drawViewIcon(Painter& p, int icon, glm::vec2 c, const glm::vec4& color, const glm::vec4& bg)
{
	if (p.icon(icon == 0 ? ShapeIcon::Zoom : ShapeIcon::Pan, { c.x - 8.f, c.y - 8.f, c.x + 8.f, c.y + 8.f }, color))
		return;
	if (icon == 0) {
		p.circle(c + glm::vec2(-1.5f), 4.75f, bg, color, 1.5f);
		p.line(c + glm::vec2(1.5f), c + glm::vec2(5.5f), color, 2.f);
		return;
	}
	fourArrows(p, c, 6.f, color);
}

/// The mode buttons' icons, about 12 units across, centred on c.
enum class ModeIcon { Move, Rotate, Scale, World, Local, Snap };
static_assert(int(ShapeIcon::Snap) - int(ShapeIcon::Move) == int(ModeIcon::Snap) - int(ModeIcon::Move),
	"ShapeIcon has the mode icons in ModeIcon's order");

void drawModeIcon(Painter& p, ModeIcon icon, glm::vec2 c, const glm::vec4& color)
{
	// ShapeIcon has the mode icons in this order, drawn about the grid's centre
	if (p.icon(ShapeIcon(int(ShapeIcon::Move) + int(icon)), { c.x - 8.f, c.y - 8.f, c.x + 8.f, c.y + 8.f }, color))
		return;
	auto arc = [&](glm::vec2 o, glm::vec2 r, float a0, float a1, float width) {
		std::vector<glm::vec2> pts;
		const int n = 14;
		for (int i = 0; i <= n; ++i) {
			const float a = glm::radians(a0 + (a1 - a0) * float(i) / float(n));
			pts.push_back(o + glm::vec2(std::cos(a), std::sin(a)) * r);
		}
		p.polyline(pts, color, width);
	};
	switch (icon) {
	case ModeIcon::Move:
		fourArrows(p, c, 5.5f, color);
		break;
	case ModeIcon::Rotate: {
		// three quarters of a turn, clockwise, ending in an arrowhead
		const float r = 4.8f, a1 = 315.f;
		arc(c, glm::vec2(r), 15.f, a1 - 14.f, 1.6f);
		const float a = glm::radians(a1);
		const glm::vec2 end = c + glm::vec2(std::cos(a), std::sin(a)) * r;
		arrowHead(p, end + glm::vec2(-std::sin(a), std::cos(a)) * 1.5f, glm::vec2(-std::sin(a), std::cos(a)), 3.f, color);
		break;
	}
	case ModeIcon::Scale:
		// a small box stretched to the far corner
		p.rect({ c.x - 5.5f, c.y + 0.5f, c.x - 0.5f, c.y + 5.5f }, color);
		p.line(c + glm::vec2(-0.5f, 0.5f), c + glm::vec2(3.2f, -3.2f), color, 1.5f);
		arrowHead(p, c + glm::vec2(5.f, -5.f), glm::normalize(glm::vec2(1.f, -1.f)), 2.6f, color);
		p.line(c + glm::vec2(-5.5f, -1.5f), c + glm::vec2(-5.5f, -5.5f), color, 1.f);
		p.line(c + glm::vec2(-5.5f, -5.5f), c + glm::vec2(-1.5f, -5.5f), color, 1.f);
		p.line(c + glm::vec2(1.5f, 5.5f), c + glm::vec2(5.5f, 5.5f), color, 1.f);
		p.line(c + glm::vec2(5.5f, 5.5f), c + glm::vec2(5.5f, 1.5f), color, 1.f);
		break;
	case ModeIcon::World:
		// a globe
		strokeCircle(p, c, 5.5f, color, 1.25f);
		arc(c, glm::vec2(2.4f, 5.5f), -90.f, 270.f, 1.f);
		p.line(c - glm::vec2(5.5f, 0.f), c + glm::vec2(5.5f, 0.f), color, 1.f);
		break;
	case ModeIcon::Local: {
		// a cube: the object's own frame
		const glm::vec2 v[] = { { 0.f, -5.5f }, { 4.8f, -2.75f }, { 4.8f, 2.75f }, { 0.f, 5.5f }, { -4.8f, 2.75f }, { -4.8f, -2.75f } };
		for (int i = 0; i < 6; ++i)
			p.line(c + v[i], c + v[(i + 1) % 6], color, 1.25f);
		for (int i : { 1, 3, 5 })
			p.line(c, c + v[i], color, 1.f);
		break;
	}
	case ModeIcon::Snap:
		// a magnet, poles up
		arc(c + glm::vec2(0.f, 0.5f), glm::vec2(4.f), 0.f, 180.f, 2.5f);
		p.line(c + glm::vec2(-4.f, 0.5f), c + glm::vec2(-4.f, -2.5f), color, 2.5f);
		p.line(c + glm::vec2(4.f, 0.5f), c + glm::vec2(4.f, -2.5f), color, 2.5f);
		p.rect({ c.x - 5.25f, c.y - 5.5f, c.x - 2.75f, c.y - 3.5f }, color);
		p.rect({ c.x + 2.75f, c.y - 5.5f, c.x + 5.25f, c.y - 3.5f }, color);
		break;
	}
}

void drawShape(Painter& p, const gizmo::Shape& s)
{
	switch (s.kind) {
	case gizmo::Shape::Line: p.line(s.a, s.b, s.color, s.width); break;
	case gizmo::Shape::Triangle: p.triangle(s.a, s.b, s.c, s.color); break;
	case gizmo::Shape::Disc:
		if (s.borderWidth > 0.f) p.circle(s.a, s.width, s.color, s.border, s.borderWidth);
		else p.circle(s.a, s.width, s.color);
		break;
	case gizmo::Shape::Label:
		if (s.text)
			p.text({ s.a.x - 14.f, s.a.y - 8.f, s.a.x + 14.f, s.a.y + 8.f }, s.text, s.color, Align::Center, true);
		break;
	}
}

} // namespace

gizmo::OrbitAngles ViewportView::viewGoal() const
{
	return m_tween.active() ? m_tween.target() : orbitAngles();
}

int ViewportView::pickModeButton(glm::vec2 mouse)
{
	if (!transformTrack())
		return -1;
	const std::vector<Box> boxes = buttonBoxes();
	for (size_t i = 0; i < boxes.size(); ++i)
		if (boxes[i].contains(mouse))
			return int(i);
	return -1;
}

void ViewportView::update(float dt)
{
	if (!m_tween.active())
		return;
	const gizmo::OrbitAngles a = m_tween.step(dt);
	camera.yaw = a.yaw;
	camera.pitch = a.pitch;
}

void ViewportView::turnTo(gizmo::OrbitAngles a)
{
	m_tween.start(orbitAngles(), a);
}

bool ViewportView::animating() const
{
	if (m_tween.active())
		return true;
	for (const LoggedEvent& le : m_events)
		if (m_now - le.wall <= kEventShown + kEventFade)
			return true;
	return false;
}

void ViewportView::lookFrom(gizmo::ViewAxis axis)
{
	turnTo(gizmo::axisView(axis, viewGoal()));
}

glm::vec2 ViewportView::viewButton(int i) const
{
	const float below = viewGizmo.radius + viewGizmo.ball + 4.f + kViewButtonRadius + 6.f;
	return m_viewCenter + glm::vec2(i == 0 ? -(kViewButtonRadius + 3.f) : kViewButtonRadius + 3.f, below);
}

int ViewportView::pickViewButton(glm::vec2 mouse) const
{
	for (int i = 0; i < 2; ++i)
		if (glm::distance(viewButton(i), mouse) <= kViewButtonRadius + 1.f)
			return i;
	return -1;
}

void ViewportView::drawViewGizmo(Painter& p)
{
	const glm::mat4 view = camera.view();
	const bool idle = m_drag == Drag::None && m_area.contains(m_mouse) && pickModeButton(m_mouse) < 0;
	const gizmo::ViewGizmo::Pick hot = idle ? viewGizmo.pick(view, m_viewCenter, m_mouse)
		: m_drag == Drag::ViewBall ? gizmo::ViewGizmo::Pick{ gizmo::ViewGizmo::Pick::Axis, m_pressAxis }
		: gizmo::ViewGizmo::Pick{};
	const bool hover = hot.hit != gizmo::ViewGizmo::Pick::None || m_drag == Drag::ViewOrbit;
	for (const gizmo::Shape& s : viewGizmo.shapes(view, m_viewCenter, hot, hover))
		drawShape(p, s);
	const int hotButton = idle ? pickViewButton(m_mouse) : -1;
	for (int i = 0; i < 2; ++i) {
		const bool active = (i == 0 && m_drag == Drag::ViewZoom) || (i == 1 && m_drag == Drag::ViewPan);
		const glm::vec2 c = viewButton(i);
		const glm::vec4 bg = active ? theme::select
			: i == hotButton ? glm::vec4(0.22f, 0.23f, 0.27f, 1.f) : glm::vec4(0.12f, 0.125f, 0.14f, 1.f);
		p.circle(c, kViewButtonRadius, bg, theme::border);
		drawViewIcon(p, i, c, active || i == hotButton ? theme::text : theme::dim, bg);
	}
}

void ViewportView::frame(const RenderList& list)
{
	glm::vec3 mn(1e30f), mx(-1e30f);
	if (!growBounds(list, mn, mx)) {
		mn = glm::vec3(-1.f, 0.f, -1.f);
		mx = glm::vec3(1.f, 2.f, 1.f);
	}
	camera.frame(mn, mx);
}

void ViewportView::eventFired(const FiredEvent& e, double wallTime)
{
	m_events.push_back({ e, wallTime });
	while (m_events.size() > 8)
		m_events.pop_front();
}

void ViewportView::draw(Painter& p, const Box& area)
{
	m_area = area;
	Document& doc = m_app.doc();
	const Box inner = area.inset(10.f);
	const float lh = 16.f;
	char buf[160];

	// top left: what and when
	p.text({ inner.x0, inner.y0, inner.x1, inner.y0 + lh }, doc.effect.name + (doc.dirty() ? "  *" : ""), theme::text, Align::Left, false, true);
	std::string stage;
	if (const int si = doc.effect.stageAt(m_app.time()); si >= 0) {
		const Stage& s = doc.effect.stages[size_t(si)];
		const bool more = si + 1 < int(doc.effect.stages.size());
		stage = "   stage " + std::to_string(si + 1) + ": " + s.name;
		if (s.loop) stage += more ? "  (looping, N: next)" : "  (looping)";
	}
	if (m_app.crossfadeTime() >= 0.f) stage += "  crossfading";
	std::snprintf(buf, sizeof(buf), "%s  %.2f / %.2f s%s%s", m_app.playing() ? "playing" : "paused",
		double(m_app.time()), double(doc.effect.duration), doc.effect.loop ? "  loop" : "", stage.c_str());
	p.text({ inner.x0, inner.y0 + lh, inner.x1, inner.y0 + 2 * lh }, buf, theme::dim, Align::Left, true, true);

	// top right: stats
	std::snprintf(buf, sizeof(buf), "%.0f fps   %zu particles   %zu draws", double(stats.fps), stats.particles, stats.drawCalls);
	p.text({ inner.x0, inner.y0, inner.x1, inner.y0 + lh }, buf, theme::dim, Align::Right, true, true);

	// view gizmo in the top-right corner, under the stats
	const float viewR = viewGizmo.radius + viewGizmo.ball + 4.f;
	m_viewCenter = { inner.x1 - viewR, inner.y0 + lh + 6.f + viewR };
	m_buttonRow = { inner.x0, inner.y0 + 2.f * lh + 8.f, inner.x0, inner.y0 + 2.f * lh + 28.f };
	drawViewGizmo(p);

	// fired events under it, newest at the bottom, fading out
	float y = viewButton(0).y + kViewButtonRadius + 8.f;
	for (const LoggedEvent& le : m_events) {
		const double age = m_now - le.wall;
		const float a = float(std::clamp(1.0 - (age - kEventShown) / kEventFade, 0.0, 1.0));
		if (a <= 0.f) continue;
		std::snprintf(buf, sizeof(buf), "%.2fs  %s%s%s", double(le.event.time), le.event.name.c_str(),
			le.event.payload.empty() ? "" : "  ", le.event.payload.c_str());
		p.diamond({ inner.x1 - p.textWidth(buf, true) - 12.f, y + 8.f }, 6.f, theme::withAlpha(theme::key, a));
		p.text({ inner.x0, y, inner.x1, y + lh }, buf, theme::withAlpha(theme::key, a), Align::Right, true, true);
		y += lh;
	}

	// bottom: problems, then the controls hint
	float by = inner.y1 - lh;
	p.text({ inner.x0, by, inner.x1, by + lh },
		"drag: orbit   right/middle drag: pan   wheel: zoom   F: frame   G: grid   W/E/R: move/rotate/scale   X: world/local   cmd: snap   1/3/7: front/right/top",
		theme::withAlpha(theme::dim, 0.7f), Align::Left, true, true);
	for (auto it = stats.problems.rbegin(); it != stats.problems.rend(); ++it) {
		by -= lh;
		p.text({ inner.x0, by, inner.x1, by + lh }, "! " + *it, { 1.f, 0.45f, 0.4f, 1.f }, Align::Left, true, true);
	}

	Track* t = transformTrack();
	if (!t) {
		gizmo.setHot(gizmo::Part::None);
		return;
	}

	// mode buttons: icon, then label; widths fit the labels
	constexpr float kPad = 7.f, kIcon = 12.f, kGap = 5.f;
	for (int i = 0; i < 5; ++i) {
		const float text = i == 3 ? std::max(p.textWidth("World", true), p.textWidth("Local", true))
			: p.textWidth(kButtonLabels[i], true);
		m_buttonW[i] = std::ceil(kPad + kIcon + kGap + text + kPad + 1.f);
	}
	const std::vector<Box> boxes = buttonBoxes();
	m_buttonRow.x1 = boxes.back().x1;
	const int hoverButton = [&] {
		for (size_t i = 0; i < boxes.size(); ++i)
			if (boxes[i].contains(m_mouse)) return int(i);
		return -1;
	}();
	for (size_t i = 0; i < boxes.size(); ++i) {
		const bool on = (i < 3 && int(gizmo.mode) == int(i)) || (i == 3 && gizmo.space == gizmo::Space::Local) || (i == 4 && snap);
		glm::vec4 bg = on ? theme::withAlpha(theme::select, 0.85f) : glm::vec4(0.1f, 0.105f, 0.12f, 0.8f);
		if (int(i) == hoverButton && m_drag == Drag::None) bg = on ? theme::select : glm::vec4(0.2f, 0.21f, 0.24f, 0.9f);
		p.roundRect(boxes[i], bg, theme::radius, theme::border);
		const bool local = gizmo.space == gizmo::Space::Local;
		const char* label = i == 3 ? (local ? "Local" : "World") : kButtonLabels[i];
		const ModeIcon icons[] = { ModeIcon::Move, ModeIcon::Rotate, ModeIcon::Scale, local ? ModeIcon::Local : ModeIcon::World, ModeIcon::Snap };
		const glm::vec4 fg = on ? theme::text : theme::dim;
		const Box& b = boxes[i];
		drawModeIcon(p, icons[i], { b.x0 + kPad + kIcon * 0.5f, (b.y0 + b.y1) * 0.5f }, fg);
		p.text({ b.x0 + kPad + kIcon + kGap, b.y0, b.x1, b.y1 }, label, fg, Align::Left, true);
	}

	// hover: shape handles first (they are small), then the gizmo
	const gizmo::Camera cam = gizmoCamera();
	const gizmo::Transform tr = transformOf(*t);
	int hotShape = -1;
	if (m_drag == Drag::None) {
		const bool overView = viewGizmo.pick(camera.view(), m_viewCenter, m_mouse).hit != gizmo::ViewGizmo::Pick::None
			|| pickViewButton(m_mouse) >= 0;
		const bool over = m_area.contains(m_mouse) && hoverButton < 0 && !overView;
		const gizmo::Part part = over ? gizmo.pick(cam, tr, m_mouse) : gizmo::Part::None;
		hotShape = over && !isCenter(part) ? pickShape(*t, m_mouse) : -1;
		gizmo.setHot(hotShape < 0 ? part : gizmo::Part::None);
	}

	for (const gizmo::Shape& s : gizmo.shapes(cam, tr))
		drawShape(p, s);

	const glm::mat4 m = t->transform.eval(t->localTime(m_app.time()));
	const auto handles = shapeHandles(*t);
	for (size_t i = 0; i < handles.size(); ++i) {
		const ShapeHandle& h = handles[i];
		glm::vec2 s;
		if (!cam.project(glm::vec3(m * glm::vec4(h.origin + h.dir * h.param, 1.f)), s))
			continue;
		const bool lit = int(i) == hotShape
			|| (m_drag == Drag::Shape && h.prop == m_shape.prop && h.component == m_shape.component);
		p.diamond(s, 7.f, theme::border);
		p.diamond(s, 5.5f, lit ? glm::vec4(1.f, 0.82f, 0.25f, 1.f) : glm::vec4(1.f, 0.6f, 0.2f, 1.f));
	}

	// what the drag is doing, next to the mouse
	std::string readout;
	if (m_drag == Drag::Gizmo) {
		readout = gizmo.readout();
	} else if (m_drag == Drag::Shape) {
		if (const Property* pr = findProperty(m_app.doc().props, m_shape.prop)) {
			const float v = getValue(*pr, m_app.doc().propTime(*pr, m_app.time()))[m_shape.component];
			static const char* kAxis[] = { " x", " y", " z" };
			readout = pr->label + (pr->kind == PropKind::Vec3 || pr->kind == PropKind::Vec3Curve ? kAxis[m_shape.component] : "") + " " + formatNumber(v);
		}
	}
	if (!readout.empty()) {
		const float w = p.textWidth(readout, true) + 12.f;
		const Box b{ m_mouse.x + 16.f, m_mouse.y - 26.f, m_mouse.x + 16.f + w, m_mouse.y - 8.f };
		p.roundRect(b, glm::vec4(0.06f, 0.065f, 0.075f, 0.85f), theme::radius);
		p.text(b, readout, theme::text, Align::Center, true);
	}
}

void ViewportView::mouseDown(const MouseEvent& e)
{
	m_dragButton = e.button;
	m_last = e.pos;
	m_mouse = e.pos;
	m_drag = Drag::Camera;
	if (e.button == 0) {
		// the mode buttons are drawn over the view gizmo, which sits on
		// top of everything else
		if (const int b = pickModeButton(e.pos); b >= 0) {
			pressButton(b);
			m_drag = Drag::Button;
			return;
		}
		if (const int b = pickViewButton(e.pos); b >= 0) {
			m_drag = b == 0 ? Drag::ViewZoom : Drag::ViewPan;
			return;
		}
		const gizmo::ViewGizmo::Pick v = viewGizmo.pick(camera.view(), m_viewCenter, e.pos);
		if (v.hit == gizmo::ViewGizmo::Pick::Axis) {
			m_drag = Drag::ViewBall;	// a click snaps, a drag orbits
			m_pressAxis = v.axis;
			m_pressPos = e.pos;
			return;
		}
		if (v.hit == gizmo::ViewGizmo::Pick::Body) {
			m_drag = Drag::ViewOrbit;
			return;
		}
	}
	if (e.button != 0 || e.mods.shift)
		return;
	Track* t = transformTrack();
	if (!t)
		return;

	Document& doc = m_app.doc();
	const bool center = isCenter(gizmo.pick(gizmoCamera(), transformOf(*t), e.pos));
	if (const int s = center ? -1 : pickShape(*t, e.pos); s >= 0) {
		m_shape = shapeHandles(*t)[size_t(s)];
		glm::vec3 ro, rd;
		gizmoCamera().ray(e.pos, ro, rd);
		const glm::mat4 m = t->transform.eval(t->localTime(m_app.time()));
		if (gizmo::closestOnLine(ro, rd, glm::vec3(m * glm::vec4(m_shape.origin, 1.f)), glm::mat3(m) * m_shape.dir, m_shapeGrab)) {
			m_drag = Drag::Shape;
			doc.sel.prop = m_shape.prop;
			doc.sel.key = -1;
			return;
		}
	}

	if (gizmo.begin(gizmoCamera(), transformOf(*t), e.pos)) {
		m_drag = Drag::Gizmo;
		doc.sel.prop = kTransformProps[int(gizmo.mode)];
		doc.sel.key = -1;
	}
}

void ViewportView::mouseDrag(const MouseEvent& e)
{
	const glm::vec2 d = e.pos - m_last;
	m_last = e.pos;
	m_mouse = e.pos;
	const bool snapping = snap != e.mods.command();
	switch (m_drag) {
	case Drag::Gizmo:
		setTransform(gizmo.drag(gizmoCamera(), e.pos, snapping ? &snapSteps : nullptr));
		return;
	case Drag::Shape:
		dragShape(e.pos, snapping);
		return;
	case Drag::Button:
		return;
	case Drag::ViewBall:
		if (glm::distance(e.pos, m_pressPos) <= 3.f)
			return;
		m_drag = Drag::ViewOrbit;
		m_tween.stop();
		camera.orbit(e.pos.x - m_pressPos.x, e.pos.y - m_pressPos.y);
		return;
	case Drag::ViewOrbit:
		m_tween.stop();
		camera.orbit(d.x, d.y);
		return;
	case Drag::ViewZoom:
		camera.zoom(-d.y * 0.05f);	// drag up to zoom in
		return;
	case Drag::ViewPan:
		camera.pan(d.x, d.y, m_area.h());
		return;
	default:
		break;
	}
	m_tween.stop();
	if (m_dragButton == 0 && !e.mods.shift) camera.orbit(d.x, d.y);
	else camera.pan(d.x, d.y, m_area.h());
}

void ViewportView::mouseUp(const MouseEvent&)
{
	if (m_drag == Drag::ViewBall)
		turnTo(gizmo::clickTarget(m_pressAxis, viewGoal()));
	gizmo.end();
	m_drag = Drag::None;
	m_dragButton = -1;
}

void ViewportView::wheel(glm::vec2, float delta, const Modifiers&) { camera.zoom(delta); }

} // namespace fx
