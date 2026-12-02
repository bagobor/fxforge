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

void addCircle(std::vector<LineVertex>& out, const glm::mat4& m, glm::vec3 center, float r, int axis, const glm::vec4& c)
{
	const int n = 48;
	auto at = [&](int i) {
		const float a = float(i) / float(n) * glm::two_pi<float>();
		const float s = std::sin(a) * r, co = std::cos(a) * r;
		if (axis == 0) return center + glm::vec3(0.f, co, s);
		if (axis == 1) return center + glm::vec3(co, 0.f, s);
		return center + glm::vec3(co, s, 0.f);
	};
	for (int i = 0; i < n; ++i)
		addLine(out, m, at(i), at(i + 1), c);
}

} // namespace

std::vector<LineVertex> ViewportView::gizmos()
{
	std::vector<LineVertex> out;
	const Track* t = transformTrack();
	if (!t)
		return out;
	const glm::mat4 m = t->transform.eval(t->localTime(m_app.time()));

	const EmitterParams* e = nullptr;
	if (const auto* p = t->as<ParticleTrackData>()) e = &p->emitter;
	if (const auto* b = t->as<BakedParticleTrackData>()) e = &b->source;
	if (!e)
		return out;
	const glm::vec4 c{ 1.f, 0.75f, 0.3f, 0.8f };
	switch (e->shape) {
	case EmitterShape::Point:
		addLine(out, m, { -0.08f, 0.f, 0.f }, { 0.08f, 0.f, 0.f }, c);
		addLine(out, m, { 0.f, 0.f, -0.08f }, { 0.f, 0.f, 0.08f }, c);
		break;
	case EmitterShape::Sphere:
		for (int a = 0; a < 3; ++a) addCircle(out, m, glm::vec3(0.f), e->radius, a, c);
		break;
	case EmitterShape::Ring:
		addCircle(out, m, glm::vec3(0.f), e->radius, 1, c);
		break;
	case EmitterShape::Cone: {
		addCircle(out, m, glm::vec3(0.f), std::max(e->radius, 0.01f), 1, c);
		// the spread at one unit up
		const float h = 1.f;
		const float top = e->radius + std::tan(glm::radians(std::min(e->coneAngle, 89.f))) * h;
		addCircle(out, m, { 0.f, h, 0.f }, top, 1, theme::withAlpha(c, 0.5f));
		for (int i = 0; i < 4; ++i) {
			const float a = float(i) * glm::half_pi<float>();
			const glm::vec3 d{ std::cos(a), 0.f, std::sin(a) };
			addLine(out, m, d * e->radius, d * top + glm::vec3(0.f, h, 0.f), theme::withAlpha(c, 0.5f));
		}
		break;
	}
	case EmitterShape::Box: {
		const glm::vec3 hs = e->boxSize * 0.5f;
		for (int i = 0; i < 4; ++i) {
			const float sx = (i & 1) ? 1.f : -1.f, sz = (i & 2) ? 1.f : -1.f;
			addLine(out, m, { sx * hs.x, -hs.y, sz * hs.z }, { sx * hs.x, hs.y, sz * hs.z }, c);
			for (float sy : { -1.f, 1.f }) {
				addLine(out, m, { -hs.x, sy * hs.y, sz * hs.z }, { hs.x, sy * hs.y, sz * hs.z }, c);
				addLine(out, m, { sx * hs.x, sy * hs.y, -hs.z }, { sx * hs.x, sy * hs.y, hs.z }, c);
			}
		}
		break;
	}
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
	const glm::vec3 values[] = { g.position, g.rotation, g.scale };
	const glm::vec3 current[] = { now.position, now.rotation, now.scale };
	for (int i = 0; i < 3; ++i) {
		if (values[i] == current[i])
			continue;	// don't key what the drag didn't change
		if (const Property* p = findProperty(doc.props, kTransformProps[i]))
			setValue(*p, doc.propTime(*p, m_app.time()), glm::vec4(values[i], 0.f));
	}
}

std::vector<ViewportView::ShapeHandle> ViewportView::shapeHandles(Track& t)
{
	std::vector<ShapeHandle> out;
	// baked tracks play their cache: their source shape is read only here
	const auto* pd = t.as<ParticleTrackData>();
	if (!pd)
		return out;
	const EmitterParams& e = pd->emitter;
	switch (e.shape) {
	case EmitterShape::Sphere:
	case EmitterShape::Ring:
	case EmitterShape::Cone: {
		ShapeHandle r;
		r.prop = "emitter.radius";
		r.param = e.radius;
		out.push_back(r);
		if (e.shape == EmitterShape::Cone) {
			ShapeHandle a;
			a.prop = "emitter.coneAngle";
			a.origin = { 0.f, 1.f, 0.f };
			a.angle = true;
			a.base = e.radius;
			a.param = e.radius + std::tan(glm::radians(std::min(e.coneAngle, 89.f)));
			out.push_back(a);
		}
		break;
	}
	case EmitterShape::Box:
		for (int i = 0; i < 3; ++i) {
			ShapeHandle b;
			b.prop = "emitter.boxSize";
			b.component = i;
			b.dir = glm::vec3(0.f);
			b.dir[i] = 1.f;
			b.param = e.boxSize[i] * 0.5f;
			b.scale = 2.f;
			out.push_back(b);
		}
		break;
	case EmitterShape::Point:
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
	const float widths[] = { 50.f, 54.f, 50.f, 54.f, 46.f };
	for (int i = 0; i < 5; ++i) {
		if (i == 3 || i == 4) x += 8.f;	// gaps before World/Local and Snap
		out.push_back({ x, m_buttonRow.y0, x + widths[i], m_buttonRow.y1 });
		x += widths[i];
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

void ViewportView::frame(const RenderList& list)
{
	glm::vec3 mn(1e30f), mx(-1e30f);
	bool any = false;
	for (const ParticleVisual& p : list.particles) {
		mn = glm::min(mn, p.pos - glm::vec3(p.size));
		mx = glm::max(mx, p.pos + glm::vec3(p.size));
		any = true;
	}
	for (const MeshDraw& d : list.meshes) {
		if (!d.model) continue;
		for (const MeshNodeDraw& n : d.nodes) {
			for (int i = 0; i < 8; ++i) {
				const glm::vec3 c{ (i & 1) ? d.model->boundsMax.x : d.model->boundsMin.x,
					(i & 2) ? d.model->boundsMax.y : d.model->boundsMin.y,
					(i & 4) ? d.model->boundsMax.z : d.model->boundsMin.z };
				const glm::vec3 w = glm::vec3(n.world * glm::vec4(c, 1.f));
				mn = glm::min(mn, w);
				mx = glm::max(mx, w);
			}
			any = true;
		}
	}
	if (!any) {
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
	p.text({ inner.x0, inner.y0, inner.x1, inner.y0 + lh }, doc.effect.name + (doc.dirty() ? "  *" : ""), theme::text);
	std::snprintf(buf, sizeof(buf), "%s  %.2f / %.2f s%s", m_app.playing() ? "playing" : "paused",
		double(m_app.time()), double(doc.effect.duration), doc.effect.loop ? "  loop" : "");
	p.text({ inner.x0, inner.y0 + lh, inner.x1, inner.y0 + 2 * lh }, buf, theme::dim, Align::Left, true);

	// top right: stats
	std::snprintf(buf, sizeof(buf), "%.0f fps   %zu particles   %zu draws", double(stats.fps), stats.particles, stats.drawCalls);
	p.text({ inner.x0, inner.y0, inner.x1, inner.y0 + lh }, buf, theme::dim, Align::Right, true);

	// fired events, newest at the bottom, fading out
	float y = inner.y0 + lh + 6.f;
	for (const LoggedEvent& le : m_events) {
		const float age = float(m_now - le.wall);
		const float a = std::clamp(1.f - (age - 1.5f) / 1.5f, 0.f, 1.f);
		if (a <= 0.f) continue;
		std::snprintf(buf, sizeof(buf), "%.2fs  %s%s%s", double(le.event.time), le.event.name.c_str(),
			le.event.payload.empty() ? "" : "  ", le.event.payload.c_str());
		p.diamond({ inner.x1 - p.textWidth(buf, true) - 12.f, y + 8.f }, 6.f, theme::withAlpha(theme::key, a));
		p.text({ inner.x0, y, inner.x1, y + lh }, buf, theme::withAlpha(theme::key, a), Align::Right, true);
		y += lh;
	}

	// bottom: problems, then the controls hint
	float by = inner.y1 - lh;
	p.text({ inner.x0, by, inner.x1, by + lh },
		"drag: orbit   right/middle drag: pan   wheel: zoom   F: frame   G: grid   W/E/R: move/rotate/scale   X: world/local   cmd: snap",
		theme::withAlpha(theme::dim, 0.7f), Align::Left, true);
	for (auto it = stats.problems.rbegin(); it != stats.problems.rend(); ++it) {
		by -= lh;
		p.text({ inner.x0, by, inner.x1, by + lh }, "! " + *it, { 1.f, 0.45f, 0.4f, 1.f }, Align::Left, true);
	}

	Track* t = transformTrack();
	m_buttonRow = { inner.x0, inner.y0 + 2.f * lh + 8.f, inner.x0, inner.y0 + 2.f * lh + 28.f };
	if (!t) {
		gizmo.setHot(gizmo::Part::None);
		return;
	}

	// mode buttons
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
		p.rect(boxes[i], bg);
		p.frame(boxes[i], theme::border);
		const char* label = i == 3 ? (gizmo.space == gizmo::Space::Local ? "Local" : "World") : kButtonLabels[i];
		p.text(boxes[i], label, on ? theme::text : theme::dim, Align::Center, true);
	}

	// hover: shape handles first (they are small), then the gizmo
	const gizmo::Camera cam = gizmoCamera();
	const gizmo::Transform tr = transformOf(*t);
	int hotShape = -1;
	if (m_drag == Drag::None) {
		const bool over = m_area.contains(m_mouse) && hoverButton < 0;
		const gizmo::Part part = over ? gizmo.pick(cam, tr, m_mouse) : gizmo::Part::None;
		hotShape = over && !isCenter(part) ? pickShape(*t, m_mouse) : -1;
		gizmo.setHot(hotShape < 0 ? part : gizmo::Part::None);
	}

	for (const gizmo::Shape& s : gizmo.shapes(cam, tr)) {
		if (s.kind == gizmo::Shape::Line) p.line(s.a, s.b, s.color, s.width);
		else p.triangle(s.a, s.b, s.c, s.color);
	}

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
			readout = pr->label + (pr->kind == PropKind::Vec3 ? kAxis[m_shape.component] : "") + " " + formatNumber(v);
		}
	}
	if (!readout.empty()) {
		const float w = p.textWidth(readout, true) + 12.f;
		const Box b{ m_mouse.x + 16.f, m_mouse.y - 26.f, m_mouse.x + 16.f + w, m_mouse.y - 8.f };
		p.rect(b, glm::vec4(0.06f, 0.065f, 0.075f, 0.85f));
		p.text(b, readout, theme::text, Align::Center, true);
	}
}

void ViewportView::mouseDown(const MouseEvent& e)
{
	m_dragButton = e.button;
	m_last = e.pos;
	m_mouse = e.pos;
	m_drag = Drag::Camera;
	if (e.button != 0 || e.mods.shift)
		return;
	Track* t = transformTrack();
	if (!t)
		return;

	const std::vector<Box> boxes = buttonBoxes();
	for (size_t i = 0; i < boxes.size(); ++i) {
		if (boxes[i].contains(e.pos)) {
			pressButton(int(i));
			m_drag = Drag::Button;
			return;
		}
	}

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
	default:
		break;
	}
	if (m_dragButton == 0 && !e.mods.shift) camera.orbit(d.x, d.y);
	else camera.pan(d.x, d.y, m_area.h());
}

void ViewportView::mouseUp(const MouseEvent&)
{
	gizmo.end();
	m_drag = Drag::None;
	m_dragButton = -1;
}

void ViewportView::wheel(glm::vec2, float delta, const Modifiers&) { camera.zoom(delta); }

} // namespace fx
