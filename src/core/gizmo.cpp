#include "core/gizmo.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/euler_angles.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace fx::gizmo {

namespace {

const glm::vec4 kAxisColor[3] = {
	{ 0.95f, 0.3f, 0.3f, 1.f },
	{ 0.4f, 0.9f, 0.35f, 1.f },
	{ 0.35f, 0.55f, 1.f, 1.f },
};
const glm::vec4 kHot{ 1.f, 0.82f, 0.25f, 1.f };
const glm::vec4 kScreen{ 0.85f, 0.87f, 0.9f, 1.f };
const char kAxisName[3] = { 'x', 'y', 'z' };

constexpr int kRingSegments = 64;
constexpr float kPickDistance = 7.f;	// screen units
constexpr float kRingRadius = 0.9f;		// of the axis length
constexpr float kScreenRing = 1.12f;	// of the axis length, on screen

int axisOf(Part p)
{
	switch (p) {
	case Part::MoveX: case Part::RotateX: case Part::ScaleX: case Part::MoveYZ: return 0;
	case Part::MoveY: case Part::RotateY: case Part::ScaleY: case Part::MoveZX: return 1;
	case Part::MoveZ: case Part::RotateZ: case Part::ScaleZ: case Part::MoveXY: return 2;
	default: return -1;
	}
}

Part movePart(int i) { return Part(int(Part::MoveX) + i); }
Part planePart(int i) { return Part(int(Part::MoveYZ) + i); }
Part rotatePart(int i) { return Part(int(Part::RotateX) + i); }
Part scalePart(int i) { return Part(int(Part::ScaleX) + i); }

bool isMove(Part p) { return p >= Part::MoveX && p <= Part::MoveScreen; }
bool isRotate(Part p) { return p >= Part::RotateX && p <= Part::RotateScreen; }
bool isPlane(Part p) { return p >= Part::MoveYZ && p <= Part::MoveXY; }

glm::vec2 perp(glm::vec2 v) { return { -v.y, v.x }; }

bool insideQuad(glm::vec2 p, const std::array<glm::vec2, 4>& q)
{
	// convex, either winding
	float sign = 0.f;
	for (int i = 0; i < 4; ++i) {
		const glm::vec2 e = q[(i + 1) % 4] - q[i];
		const glm::vec2 d = p - q[i];
		const float c = e.x * d.y - e.y * d.x;
		if (c == 0.f) continue;
		if (sign == 0.f) sign = c;
		else if ((c > 0.f) != (sign > 0.f)) return false;
	}
	return true;
}

glm::vec3 anyPerpendicular(const glm::vec3& v)
{
	const glm::vec3 o = std::abs(v.x) < 0.9f ? glm::vec3(1.f, 0.f, 0.f) : glm::vec3(0.f, 1.f, 0.f);
	return glm::normalize(glm::cross(v, o));
}

} // namespace

glm::vec4 axisColor(int i) { return kAxisColor[std::clamp(i, 0, 2)]; }

// ---- camera -------------------------------------------------------------------

glm::vec3 Camera::eye() const { return glm::vec3(glm::inverse(view)[3]); }

bool Camera::project(const glm::vec3& world, glm::vec2& screen) const
{
	const glm::vec4 c = proj * view * glm::vec4(world, 1.f);
	if (c.w <= 1e-5f)
		return false;
	const glm::vec2 ndc = glm::vec2(c) / c.w;
	screen = origin + (ndc * 0.5f + 0.5f) * size;
	return true;
}

void Camera::ray(glm::vec2 screen, glm::vec3& o, glm::vec3& d) const
{
	const glm::vec2 ndc = (screen - origin) / glm::max(size, glm::vec2(1e-3f)) * 2.f - 1.f;
	const glm::mat4 inv = glm::inverse(proj * view);
	glm::vec4 n = inv * glm::vec4(ndc, 0.f, 1.f);
	glm::vec4 f = inv * glm::vec4(ndc, 1.f, 1.f);
	n /= n.w;
	f /= f.w;
	o = glm::vec3(n);
	d = glm::normalize(glm::vec3(f - n));
}

float Camera::worldPerUnit(const glm::vec3& at) const
{
	const glm::mat4 inv = glm::inverse(view);
	const glm::vec3 forward = -glm::vec3(inv[2]);
	const float depth = std::max(glm::dot(at - glm::vec3(inv[3]), forward), 1e-3f);
	const float p11 = std::max(std::abs(proj[1][1]), 1e-4f);
	return 2.f * depth / p11 / std::max(size.y, 1.f);
}

// ---- maths --------------------------------------------------------------------------

glm::mat3 rotationMatrix(const glm::vec3& e)
{
	const glm::vec3 r = glm::radians(e);
	return glm::mat3(glm::eulerAngleYXZ(r.y, r.x, r.z));
}

glm::vec3 eulerFrom(const glm::mat3& r, const glm::vec3& near)
{
	float y = 0.f, x = 0.f, z = 0.f;
	glm::extractEulerAngleYXZ(glm::mat4(r), y, x, z);
	const glm::vec3 a = glm::degrees(glm::vec3(x, y, z));
	// the same rotation with the other pitch
	const glm::vec3 b{ 180.f - a.x, a.y + 180.f, a.z + 180.f };
	auto unwrap = [&](glm::vec3 v) {
		for (int i = 0; i < 3; ++i)
			v[i] += 360.f * std::round((near[i] - v[i]) / 360.f);
		return v;
	};
	const glm::vec3 ua = unwrap(a), ub = unwrap(b);
	auto cost = [&](const glm::vec3& v) { return glm::dot(v - near, v - near); };
	return cost(ua) <= cost(ub) ? ua : ub;
}

bool rayPlane(const glm::vec3& ro, const glm::vec3& rd, const glm::vec3& p, const glm::vec3& n, glm::vec3& hit)
{
	const float den = glm::dot(rd, n);
	if (std::abs(den) < 1e-6f)
		return false;
	const float t = glm::dot(p - ro, n) / den;
	if (t < 0.f)
		return false;
	hit = ro + rd * t;
	return true;
}

bool closestOnLine(const glm::vec3& ro, const glm::vec3& rd, const glm::vec3& lo, const glm::vec3& ld, float& t)
{
	const glm::vec3 r = lo - ro;
	const float a = glm::dot(ld, ld), b = glm::dot(ld, rd), c = glm::dot(rd, rd);
	const float d = glm::dot(ld, r), e = glm::dot(rd, r);
	// a*c - b*b, as |ld x rd|^2: the subtraction cancels catastrophically
	// for near-parallel lines (x86 leaves a few float epsilons of noise)
	const glm::vec3 x = glm::cross(ld, rd);
	const float den = glm::dot(x, x);
	if (den <= 1e-10f * std::max(a * c, 1e-12f))
		return false;
	t = (b * e - c * d) / den;
	return true;
}

float segmentDistance(glm::vec2 p, glm::vec2 a, glm::vec2 b)
{
	const glm::vec2 ab = b - a;
	const float len2 = glm::dot(ab, ab);
	const float t = len2 > 0.f ? std::clamp(glm::dot(p - a, ab) / len2, 0.f, 1.f) : 0.f;
	return glm::distance(p, a + ab * t);
}

float snapTo(float v, float step) { return step > 0.f ? std::round(v / step) * step : v; }

// ---- layout -------------------------------------------------------------------------

struct Gizmo::Frame {
	glm::vec3 o{ 0.f };
	glm::vec3 axis[3];			///< unit world axes of the handles
	glm::vec3 toEye{ 0.f, 0.f, 1.f };	///< unit, from the gizmo to the camera
	float length = 1.f;			///< world length of an axis
	bool visible = false;		///< centre in front of the camera
	glm::vec2 c{ 0.f };			///< centre on screen
	glm::vec2 end[3];			///< axis ends on screen
	bool axisShown[3] = {};		///< not pointing at the camera
	std::array<glm::vec2, 4> plane[3];	///< plane squares on screen, by normal axis
	bool planeShown[3] = {};
	std::vector<glm::vec2> ring[3];		///< ring points on screen
	std::vector<bool> ringFront[3];		///< which ring points face the camera
	std::vector<glm::vec3> ringWorld[3];
};

Gizmo::Frame Gizmo::frameOf(const Camera& cam, const Transform& t) const
{
	Frame f;
	f.o = t.position;
	const glm::mat3 r = rotationMatrix(t.rotation);
	const bool local = activeSpace() == Space::Local || activeMode() == Mode::Scale;	// scale is always local
	for (int i = 0; i < 3; ++i) {
		glm::vec3 e(0.f);
		e[i] = 1.f;
		f.axis[i] = local ? glm::normalize(r[i]) : e;
	}
	const glm::vec3 eye = cam.eye();
	f.toEye = glm::length(eye - f.o) > 1e-6f ? glm::normalize(eye - f.o) : glm::vec3(0.f, 0.f, 1.f);
	f.length = size * cam.worldPerUnit(f.o);
	f.visible = cam.project(f.o, f.c);
	if (!f.visible)
		return f;

	for (int i = 0; i < 3; ++i) {
		glm::vec2 e;
		f.axisShown[i] = cam.project(f.o + f.axis[i] * f.length, e);
		f.end[i] = e;
		// an axis pointing at the camera is too short to grab reliably
		if (glm::distance(e, f.c) < size * 0.15f)
			f.axisShown[i] = false;
	}

	// plane squares, on the side of each pair of axes that faces the camera
	for (int i = 0; i < 3; ++i) {
		const int a = (i + 1) % 3, b = (i + 2) % 3;
		const glm::vec3 da = f.axis[a] * (glm::dot(f.axis[a], f.toEye) < 0.f ? -1.f : 1.f);
		const glm::vec3 db = f.axis[b] * (glm::dot(f.axis[b], f.toEye) < 0.f ? -1.f : 1.f);
		const float s0 = 0.18f * f.length, s1 = 0.42f * f.length;
		const glm::vec3 corners[4] = { f.o + da * s0 + db * s0, f.o + da * s1 + db * s0, f.o + da * s1 + db * s1,
			f.o + da * s0 + db * s1 };
		bool ok = true;
		for (int k = 0; k < 4; ++k)
			ok = cam.project(corners[k], f.plane[i][k]) && ok;
		// edge-on planes are hidden
		f.planeShown[i] = ok && std::abs(glm::dot(f.axis[i], f.toEye)) > 0.2f;
	}

	if (activeMode() == Mode::Rotate) {
		for (int i = 0; i < 3; ++i) {
			const glm::vec3 u = f.axis[(i + 1) % 3], v = f.axis[(i + 2) % 3];
			const float rr = f.length * kRingRadius;
			for (int k = 0; k <= kRingSegments; ++k) {
				const float a = float(k) / float(kRingSegments) * glm::two_pi<float>();
				const glm::vec3 w = f.o + (u * std::cos(a) + v * std::sin(a)) * rr;
				glm::vec2 s;
				const bool inFront = cam.project(w, s);
				f.ring[i].push_back(s);
				f.ringWorld[i].push_back(w);
				f.ringFront[i].push_back(inFront && glm::dot(w - f.o, f.toEye) >= -0.02f * rr);
			}
		}
	}
	return f;
}

// ---- picking ------------------------------------------------------------------------

Part Gizmo::pick(const Camera& cam, const Transform& t, glm::vec2 m) const
{
	const Frame f = frameOf(cam, t);
	if (!f.visible)
		return Part::None;

	Part best = Part::None;
	float bestScore = kPickDistance;
	auto consider = [&](Part p, float score) {
		if (score < bestScore) {
			bestScore = score;
			best = p;
		}
	};

	switch (activeMode()) {
	case Mode::Translate:
		if (glm::distance(m, f.c) < 8.f)
			return Part::MoveScreen;
		for (int i = 0; i < 3; ++i) {
			if (f.axisShown[i]) {
				const glm::vec2 dir = glm::normalize(f.end[i] - f.c);
				consider(movePart(i), segmentDistance(m, f.c, f.end[i] + dir * 14.f));
			}
			// inside a plane square, a little behind a nearby axis line
			if (f.planeShown[i] && insideQuad(m, f.plane[i]))
				consider(planePart(i), 4.f);
		}
		break;
	case Mode::Rotate: {
		for (int i = 0; i < 3; ++i)
			for (int k = 0; k < kRingSegments; ++k)
				if (f.ringFront[i][k] && f.ringFront[i][k + 1])
					consider(rotatePart(i), segmentDistance(m, f.ring[i][k], f.ring[i][k + 1]));
		const float outer = size * kScreenRing;
		consider(Part::RotateScreen, std::abs(glm::distance(m, f.c) - outer));
		break;
	}
	case Mode::Scale:
		if (glm::distance(m, f.c) < 9.f)
			return Part::ScaleUniform;
		for (int i = 0; i < 3; ++i)
			if (f.axisShown[i])
				consider(scalePart(i), std::min(segmentDistance(m, f.c, f.end[i]), glm::distance(m, f.end[i]) - 3.f));
		break;
	}
	return best;
}

// ---- dragging -----------------------------------------------------------------------

bool Gizmo::begin(const Camera& cam, const Transform& t, glm::vec2 mouse)
{
	const Part p = pick(cam, t, mouse);
	if (p == Part::None)
		return false;
	const Frame f = frameOf(cam, t);
	m_mode = mode;
	m_space = space;
	m_active = p;
	m_start = t;
	m_grabMouse = mouse;
	m_axisLength = f.length;
	m_readout[0] = 0;

	glm::vec3 ro, rd;
	cam.ray(mouse, ro, rd);
	const glm::vec3 viewDir = -f.toEye;
	const int ai = axisOf(p);

	if (p == Part::MoveScreen || p == Part::RotateScreen || p == Part::ScaleUniform) {
		m_axis = f.toEye;
		m_normal = f.toEye;
	} else if (isPlane(p)) {
		m_axis = f.axis[ai];
		m_normal = f.axis[ai];
	} else if (isRotate(p)) {
		m_axis = f.axis[ai];
		m_normal = f.axis[ai];
	} else {
		// an axis: drag in the plane through it that faces the camera most
		m_axis = f.axis[ai];
		glm::vec3 n = viewDir - m_axis * glm::dot(viewDir, m_axis);
		m_normal = glm::length(n) > 1e-4f ? glm::normalize(n) : anyPerpendicular(m_axis);
	}

	if (!rayPlane(ro, rd, f.o, m_normal, m_grab))
		m_grab = f.o;

	if (isRotate(p) && p != Part::RotateScreen) {
		// the ring point nearest the mouse, for drags when the ring is edge-on
		size_t best = 0;
		float bd = 1e30f;
		for (size_t k = 0; k < f.ring[ai].size(); ++k) {
			const float d = glm::distance(mouse, f.ring[ai][k]);
			if (f.ringFront[ai][k] && d < bd) {
				bd = d;
				best = k;
			}
		}
		const glm::vec3 w = f.ringWorld[ai].empty() ? f.o : f.ringWorld[ai][best];
		const glm::vec3 tw = glm::cross(m_axis, w - f.o);
		glm::vec2 s0, s1;
		if (cam.project(w, s0) && cam.project(w + tw * 0.05f, s1) && glm::distance(s0, s1) > 1e-4f)
			m_tangent = glm::normalize(s1 - s0);
		else
			m_tangent = { 1.f, 0.f };
		// edge-on rings: the plane is useless, use the tangent instead
		if (std::abs(glm::dot(rd, m_axis)) < 0.2f)
			m_grab = f.o;	// marks "use the tangent"
	}
	return true;
}

Transform Gizmo::drag(const Camera& cam, glm::vec2 mouse, const Snap* snap)
{
	Transform out = m_start;
	if (m_active == Part::None)
		return out;
	glm::vec3 ro, rd;
	cam.ray(mouse, ro, rd);
	glm::vec3 hit{ 0.f };
	const bool hitOk = rayPlane(ro, rd, m_start.position, m_normal, hit);
	const int ai = axisOf(m_active);

	if (isMove(m_active)) {
		if (!hitOk)
			return out;
		const glm::vec3 d = hit - m_grab;
		if (m_active == Part::MoveScreen) {
			glm::vec3 delta = d;
			if (snap)
				for (int i = 0; i < 3; ++i) delta[i] = snapTo(delta[i], snap->move);
			out.position = m_start.position + delta;
			std::snprintf(m_readout, sizeof(m_readout), "%+.2f %+.2f %+.2f", double(delta.x), double(delta.y), double(delta.z));
		} else if (isPlane(m_active)) {
			// the two in-plane axes of the frame the drag began in
			const glm::mat3 r = rotationMatrix(m_start.rotation);
			const bool local = m_space == Space::Local;
			glm::vec3 ua(0.f), ub(0.f);
			const int a = (ai + 1) % 3, b = (ai + 2) % 3;
			ua[a] = 1.f;
			ub[b] = 1.f;
			if (local) {
				ua = glm::normalize(r[a]);
				ub = glm::normalize(r[b]);
			}
			float da = glm::dot(d, ua), db = glm::dot(d, ub);
			if (snap) {
				da = snapTo(da, snap->move);
				db = snapTo(db, snap->move);
			}
			out.position = m_start.position + ua * da + ub * db;
			std::snprintf(m_readout, sizeof(m_readout), "%c %+.2f  %c %+.2f", kAxisName[a], double(da), kAxisName[b], double(db));
		} else {
			float s = glm::dot(d, m_axis);
			if (snap) s = snapTo(s, snap->move);
			out.position = m_start.position + m_axis * s;
			std::snprintf(m_readout, sizeof(m_readout), "%c %+.2f", kAxisName[ai], double(s));
		}
		return out;
	}

	if (isRotate(m_active)) {
		float angle = 0.f;	// radians, right-handed around m_axis
		const bool tangentMode = m_active != Part::RotateScreen && m_grab == m_start.position;
		if (tangentMode || !hitOk) {
			const float radius = std::max(size * kRingRadius, 1.f);
			angle = glm::dot(mouse - m_grabMouse, m_tangent) / radius;
		} else {
			const glm::vec3 v0 = m_grab - m_start.position, v1 = hit - m_start.position;
			if (glm::length(v0) < 1e-6f || glm::length(v1) < 1e-6f)
				return out;
			angle = std::atan2(glm::dot(glm::cross(v0, v1), m_axis), glm::dot(v0, v1));
		}
		float deg = glm::degrees(angle);
		if (snap) deg = snapTo(deg, snap->angle);
		const glm::mat3 rot = glm::mat3(glm::rotate(glm::mat4(1.f), glm::radians(deg), m_axis));
		out.rotation = eulerFrom(rot * rotationMatrix(m_start.rotation), m_start.rotation);
		if (m_active == Part::RotateScreen)
			std::snprintf(m_readout, sizeof(m_readout), "view %+.1f deg", double(deg));
		else
			std::snprintf(m_readout, sizeof(m_readout), "%c %+.1f deg", kAxisName[ai], double(deg));
		return out;
	}

	// scale
	float factor = 1.f;
	if (m_active == Part::ScaleUniform) {
		const glm::vec2 d = mouse - m_grabMouse;
		factor = 1.f + (d.x - d.y) / std::max(size, 1.f);
	} else {
		if (!hitOk)
			return out;
		factor = 1.f + glm::dot(hit - m_grab, m_axis) / std::max(m_axisLength, 1e-6f);
	}
	if (snap) factor = snapTo(factor, snap->scale);
	factor = std::max(factor, 0.01f);
	auto apply = [&](int i) {
		float s = m_start.scale[i] * factor;
		if (std::abs(s) < 1e-3f) s = m_start.scale[i] < 0.f ? -1e-3f : 1e-3f;
		out.scale[i] = s;
	};
	if (m_active == Part::ScaleUniform) {
		for (int i = 0; i < 3; ++i) apply(i);
		std::snprintf(m_readout, sizeof(m_readout), "scale x%.2f", double(factor));
	} else {
		apply(ai);
		std::snprintf(m_readout, sizeof(m_readout), "%c x%.2f", kAxisName[ai], double(factor));
	}
	return out;
}

// ---- drawing ------------------------------------------------------------------------

std::vector<Shape> Gizmo::shapes(const Camera& cam, const Transform& t) const
{
	std::vector<Shape> out;
	const Frame f = frameOf(cam, t);
	if (!f.visible)
		return out;
	const Part lit = m_active != Part::None ? m_active : m_hot;
	auto colorOf = [&](Part p, const glm::vec4& base) {
		if (p == lit) return kHot;
		// while dragging, the other handles step back
		if (m_active != Part::None) return glm::vec4(glm::vec3(base), base.a * 0.3f);
		return base;
	};
	auto line = [&](glm::vec2 a, glm::vec2 b, const glm::vec4& c, float w) {
		out.push_back({ Shape::Line, a, b, {}, c, w });
	};
	auto tri = [&](glm::vec2 a, glm::vec2 b, glm::vec2 c, const glm::vec4& col) {
		out.push_back({ Shape::Triangle, a, b, c, col, 0.f });
	};
	auto square = [&](glm::vec2 c, float h, const glm::vec4& col) {
		tri(c + glm::vec2(-h, -h), c + glm::vec2(h, -h), c + glm::vec2(h, h), col);
		tri(c + glm::vec2(-h, -h), c + glm::vec2(h, h), c + glm::vec2(-h, h), col);
	};

	// back to front: the axis pointing away from the camera first
	std::array<int, 3> order{ 0, 1, 2 };
	std::sort(order.begin(), order.end(), [&](int a, int b) { return glm::dot(f.axis[a], f.toEye) < glm::dot(f.axis[b], f.toEye); });

	switch (activeMode()) {
	case Mode::Translate:
		for (int i : order) {
			if (!f.planeShown[i]) continue;
			const glm::vec4 c = colorOf(planePart(i), kAxisColor[i]);
			const auto& q = f.plane[i];
			tri(q[0], q[1], q[2], glm::vec4(glm::vec3(c), c.a * 0.35f));
			tri(q[0], q[2], q[3], glm::vec4(glm::vec3(c), c.a * 0.35f));
			for (int k = 0; k < 4; ++k)
				line(q[k], q[(k + 1) % 4], glm::vec4(glm::vec3(c), c.a * 0.8f), 1.f);
		}
		for (int i : order) {
			if (!f.axisShown[i]) continue;
			const glm::vec4 c = colorOf(movePart(i), kAxisColor[i]);
			const glm::vec2 dir = glm::normalize(f.end[i] - f.c);
			line(f.c, f.end[i], c, 2.5f);
			tri(f.end[i] + perp(dir) * 5.5f, f.end[i] - perp(dir) * 5.5f, f.end[i] + dir * 14.f, c);
		}
		square(f.c, 4.f, colorOf(Part::MoveScreen, kScreen));
		break;

	case Mode::Rotate: {
		// the view ring
		const glm::vec4 sc = colorOf(Part::RotateScreen, glm::vec4(glm::vec3(kScreen), 0.75f));
		const float outer = size * kScreenRing;
		for (int k = 0; k < kRingSegments; ++k) {
			const float a0 = float(k) / float(kRingSegments) * glm::two_pi<float>();
			const float a1 = float(k + 1) / float(kRingSegments) * glm::two_pi<float>();
			line(f.c + glm::vec2(std::cos(a0), std::sin(a0)) * outer, f.c + glm::vec2(std::cos(a1), std::sin(a1)) * outer, sc, 1.5f);
		}
		// the front halves of the axis rings
		for (int i : order) {
			const glm::vec4 c = colorOf(rotatePart(i), kAxisColor[i]);
			for (int k = 0; k < kRingSegments; ++k)
				if (f.ringFront[i][k] && f.ringFront[i][k + 1])
					line(f.ring[i][k], f.ring[i][k + 1], c, 2.5f);
		}
		square(f.c, 2.5f, glm::vec4(glm::vec3(kScreen), 0.6f));
		break;
	}

	case Mode::Scale:
		for (int i : order) {
			if (!f.axisShown[i]) continue;
			const glm::vec4 c = colorOf(scalePart(i), kAxisColor[i]);
			line(f.c, f.end[i], c, 2.5f);
			square(f.end[i], 5.f, c);
		}
		square(f.c, 6.f, colorOf(Part::ScaleUniform, kScreen));
		break;
	}
	return out;
}

} // namespace fx::gizmo
