#include "core/view_gizmo.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace fx::gizmo {

namespace {

constexpr ViewAxis kAxes[] = { ViewAxis::PosX, ViewAxis::NegX, ViewAxis::PosY, ViewAxis::NegY, ViewAxis::PosZ, ViewAxis::NegZ };
const char* kLabels[] = { "X", "-X", "Y", "-Y", "Z", "-Z" };

int indexOf(ViewAxis a) { return int(a); }
bool positive(ViewAxis a) { return (int(a) & 1) == 0; }

glm::vec4 mixWhite(const glm::vec4& c, float t) { return glm::vec4(glm::mix(glm::vec3(c), glm::vec3(1.f), t), c.a); }

void disc(std::vector<Shape>& out, glm::vec2 c, float r, const glm::vec4& color)
{
	const int n = 20;
	for (int i = 0; i < n; ++i) {
		const float a0 = float(i) / float(n) * glm::two_pi<float>();
		const float a1 = float(i + 1) / float(n) * glm::two_pi<float>();
		Shape s;
		s.kind = Shape::Triangle;
		s.a = c;
		s.b = c + glm::vec2(std::cos(a0), std::sin(a0)) * r;
		s.c = c + glm::vec2(std::cos(a1), std::sin(a1)) * r;
		s.color = color;
		out.push_back(s);
	}
}

void ring(std::vector<Shape>& out, glm::vec2 c, float r, const glm::vec4& color, float width)
{
	const int n = 24;
	for (int i = 0; i < n; ++i) {
		const float a0 = float(i) / float(n) * glm::two_pi<float>();
		const float a1 = float(i + 1) / float(n) * glm::two_pi<float>();
		Shape s;
		s.a = c + glm::vec2(std::cos(a0), std::sin(a0)) * r;
		s.b = c + glm::vec2(std::cos(a1), std::sin(a1)) * r;
		s.color = color;
		s.width = width;
		out.push_back(s);
	}
}

} // namespace

glm::vec3 axisDirection(ViewAxis a)
{
	if (a == ViewAxis::None)
		return glm::vec3(0.f);
	glm::vec3 d(0.f);
	d[indexOf(a) / 2] = positive(a) ? 1.f : -1.f;
	return d;
}

ViewAxis opposite(ViewAxis a)
{
	if (a == ViewAxis::None)
		return a;
	return ViewAxis(int(a) ^ 1);
}

glm::vec3 orbitDirection(OrbitAngles a)
{
	const float y = glm::radians(a.yaw), p = glm::radians(a.pitch);
	return { std::cos(p) * std::sin(y), std::sin(p), std::cos(p) * std::cos(y) };
}

float unwrapNear(float v, float nearDeg)
{
	return v + 360.f * std::round((nearDeg - v) / 360.f);
}

OrbitAngles axisView(ViewAxis axis, OrbitAngles current)
{
	OrbitAngles out = current;
	switch (axis) {
	case ViewAxis::PosX: out = { 90.f, 0.f }; break;
	case ViewAxis::NegX: out = { -90.f, 0.f }; break;
	case ViewAxis::PosZ: out = { 0.f, 0.f }; break;
	case ViewAxis::NegZ: out = { 180.f, 0.f }; break;
	case ViewAxis::PosY:
	case ViewAxis::NegY:
		out.yaw = 90.f * std::round(current.yaw / 90.f);
		out.pitch = axis == ViewAxis::PosY ? kMaxPitch : -kMaxPitch;
		break;
	case ViewAxis::None: return current;
	}
	out.yaw = unwrapNear(out.yaw, current.yaw);
	return out;
}

ViewAxis currentAxis(OrbitAngles a, float toleranceDeg)
{
	const glm::vec3 d = orbitDirection(a);
	// the top and bottom views stop short of the pole by 90 - kMaxPitch
	const float limit = std::cos(glm::radians(std::max(toleranceDeg, 90.f - kMaxPitch + 1e-3f)));
	for (ViewAxis ax : kAxes)
		if (glm::dot(d, axisDirection(ax)) >= limit)
			return ax;
	return ViewAxis::None;
}

OrbitAngles clickTarget(ViewAxis clicked, OrbitAngles current)
{
	if (clicked == ViewAxis::None)
		return current;
	return axisView(currentAxis(current) == clicked ? opposite(clicked) : clicked, current);
}

float ViewGizmo::ballRadius(ViewAxis a) const { return positive(a) ? ball : ball * 0.8f; }

glm::vec2 ViewGizmo::ballAt(const glm::mat4& view, glm::vec2 center, ViewAxis a, float* depth) const
{
	// the view's rotation only: the widget turns with the camera but doesn't move
	const glm::vec3 v = glm::mat3(view) * axisDirection(a);
	if (depth) *depth = v.z;
	return center + glm::vec2(v.x, -v.y) * radius;
}

ViewGizmo::Pick ViewGizmo::pick(const glm::mat4& view, glm::vec2 center, glm::vec2 mouse) const
{
	Pick best;
	float bestDepth = -1e9f;
	for (ViewAxis a : kAxes) {
		float depth = 0.f;
		const glm::vec2 s = ballAt(view, center, a, &depth);
		if (glm::distance(s, mouse) <= ballRadius(a) + 2.f && depth > bestDepth) {
			best = { Pick::Axis, a };
			bestDepth = depth;
		}
	}
	if (best.hit == Pick::None && glm::distance(center, mouse) <= radius + ball + 4.f)
		best.hit = Pick::Body;
	return best;
}

std::vector<Shape> ViewGizmo::shapes(const glm::mat4& view, glm::vec2 center, Pick hot, bool hover) const
{
	std::vector<Shape> out;
	if (hover) {
		// opaque: overlapping translucent triangles would show their seams
		disc(out, center, radius + ball + 4.f, { 0.17f, 0.175f, 0.19f, 1.f });
		ring(out, center, radius + ball + 4.f, { 0.26f, 0.27f, 0.3f, 1.f }, 1.f);
	}

	struct Item {
		ViewAxis axis;
		glm::vec2 at;
		float depth;
	};
	std::array<Item, 6> items{};
	for (size_t i = 0; i < 6; ++i) {
		items[i].axis = kAxes[i];
		items[i].at = ballAt(view, center, kAxes[i], &items[i].depth);
	}
	std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.depth < b.depth; });

	for (const Item& it : items) {
		const int i = indexOf(it.axis);
		const bool lit = hot.hit == Pick::Axis && hot.axis == it.axis;
		glm::vec4 c = axisColor(i / 2);
		// balls behind the centre are dimmer
		const float shade = 0.75f + 0.25f * std::clamp(it.depth, -1.f, 1.f);
		c = glm::vec4(glm::vec3(c) * shade, 1.f);
		if (lit) c = mixWhite(c, 0.45f);
		const float r = ballRadius(it.axis);
		if (positive(it.axis)) {
			Shape stem;
			stem.a = center;
			stem.b = it.at;
			stem.color = c;
			stem.width = 2.f;
			out.push_back(stem);
			disc(out, it.at, r, c);
		} else {
			disc(out, it.at, r, glm::vec4(glm::vec3(c) * 0.35f, 0.9f));
			ring(out, it.at, r, c, 1.5f);
		}
		if (positive(it.axis) || lit) {
			Shape label;
			label.kind = Shape::Label;
			label.a = it.at;
			label.color = positive(it.axis) ? glm::vec4(0.06f, 0.06f, 0.07f, 1.f) : glm::vec4(1.f);
			label.text = kLabels[i];
			out.push_back(label);
		}
	}
	return out;
}

void ViewTween::start(OrbitAngles from, OrbitAngles to, float seconds)
{
	m_from = from;
	m_to = to;
	m_time = 0.f;
	m_duration = std::max(seconds, 1e-3f);
	m_active = true;
}

OrbitAngles ViewTween::step(float dt)
{
	if (!m_active)
		return m_to;
	m_time = std::min(m_time + std::max(dt, 0.f), m_duration);
	const float t = m_time / m_duration;
	const float e = t * t * (3.f - 2.f * t);	// smoothstep
	if (m_time >= m_duration)
		m_active = false;
	return { glm::mix(m_from.yaw, m_to.yaw, e), glm::mix(m_from.pitch, m_to.pitch, e) };
}

} // namespace fx::gizmo
