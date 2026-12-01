#include "editor/viewport_view.h"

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
	Document& doc = m_app.doc();
	const Track* t = doc.track();
	if (!t || t->type() == TrackType::Sound || t->type() == TrackType::Events)
		return out;
	const float local = std::clamp(m_app.time() - t->start, 0.f, t->length());
	const glm::mat4 m = t->transform.eval(local);

	// axes, unscaled so they stay readable
	glm::mat4 axes = m;
	for (int i = 0; i < 3; ++i)
		axes[i] = glm::vec4(glm::normalize(glm::vec3(m[i]) + glm::vec3(1e-9f)), 0.f);
	const float len = 0.6f;
	addLine(out, axes, glm::vec3(0.f), { len, 0.f, 0.f }, { 1.f, 0.3f, 0.3f, 1.f });
	addLine(out, axes, glm::vec3(0.f), { 0.f, len, 0.f }, { 0.35f, 1.f, 0.35f, 1.f });
	addLine(out, axes, glm::vec3(0.f), { 0.f, 0.f, len }, { 0.35f, 0.55f, 1.f, 1.f });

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
	p.text({ inner.x0, by, inner.x1, by + lh }, "drag: orbit   right/middle drag: pan   wheel: zoom   F: frame   G: grid",
		theme::withAlpha(theme::dim, 0.7f), Align::Left, true);
	for (auto it = stats.problems.rbegin(); it != stats.problems.rend(); ++it) {
		by -= lh;
		p.text({ inner.x0, by, inner.x1, by + lh }, "! " + *it, { 1.f, 0.45f, 0.4f, 1.f }, Align::Left, true);
	}
}

void ViewportView::mouseDown(const MouseEvent& e)
{
	m_dragButton = e.button;
	m_last = e.pos;
}

void ViewportView::mouseDrag(const MouseEvent& e)
{
	const glm::vec2 d = e.pos - m_last;
	m_last = e.pos;
	if (m_dragButton == 0 && !e.mods.shift) camera.orbit(d.x, d.y);
	else camera.pan(d.x, d.y, m_area.h());
}

void ViewportView::mouseUp(const MouseEvent&) { m_dragButton = -1; }

void ViewportView::wheel(glm::vec2, float delta, const Modifiers&) { camera.zoom(delta); }

} // namespace fx
