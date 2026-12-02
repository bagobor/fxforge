#pragma once

// A view orientation widget in the style of ImViewGuizmo (itself after the
// navigation gizmos of Blender and Godot): the world axes as balls in a
// corner of the viewport, turning with the camera. Clicking a ball looks at
// the scene from that axis (clicking the one you already look from flips to
// the other side), and dragging the widget orbits.
//
// Like the transform gizmo it has no GPU or UI dependency: it reads the
// camera's view matrix, describes itself as 2D shapes, and works on the
// orbit camera's yaw and pitch, so tests can drive it.

#include "core/gizmo.h"

#include <glm/glm.hpp>

#include <vector>

namespace fx::gizmo {

/// The six directions a view can look from.
enum class ViewAxis { None = -1, PosX, NegX, PosY, NegY, PosZ, NegZ };

/// The direction of an axis (PosX is (1, 0, 0)).
glm::vec3 axisDirection(ViewAxis a);
/// The axis on the other side.
ViewAxis opposite(ViewAxis a);

/// Orbit camera angles in degrees: the eye sits at
/// target + distance * (cos p sin y, sin p, cos p cos y).
struct OrbitAngles {
	float yaw = 0.f;
	float pitch = 0.f;
};

/// Pitch is kept inside +-kMaxPitch so the camera's up vector stays +Y.
constexpr float kMaxPitch = 89.9f;

/// The eye direction (target to eye) for orbit angles.
glm::vec3 orbitDirection(OrbitAngles a);
/// v plus whole turns, nearest to `nearDeg`.
float unwrapNear(float v, float nearDeg);
/// The angles that look from `axis`, with yaw unwrapped near the current
/// one so the camera takes the short way. Top and bottom keep the nearest
/// quarter-turn yaw, so the view stays square to the grid.
OrbitAngles axisView(ViewAxis axis, OrbitAngles current);
/// The axis the camera looks from now, within `toleranceDeg`, or None.
ViewAxis currentAxis(OrbitAngles a, float toleranceDeg = 0.5f);
/// Where a click on `clicked` goes: that axis, or the opposite one when the
/// camera already looks from it.
OrbitAngles clickTarget(ViewAxis clicked, OrbitAngles current);

class ViewGizmo {
public:
	float radius = 40.f;	///< centre to a ball, screen units
	float ball = 9.f;		///< radius of the positive balls

	struct Pick {
		enum Hit { None, Body, Axis } hit = None;
		ViewAxis axis = ViewAxis::None;
		bool operator==(const Pick&) const = default;
	};

	/// The front-most ball under the mouse, else the body, else nothing.
	Pick pick(const glm::mat4& view, glm::vec2 center, glm::vec2 mouse) const;
	/// The widget, back to front. `hover` shows its backdrop; `hot` lights
	/// a ball and shows its label.
	std::vector<Shape> shapes(const glm::mat4& view, glm::vec2 center, Pick hot, bool hover) const;
	/// The screen position of an axis ball and its depth (larger is nearer).
	glm::vec2 ballAt(const glm::mat4& view, glm::vec2 center, ViewAxis a, float* depth = nullptr) const;
	float ballRadius(ViewAxis a) const;
};

/// An eased turn of the orbit camera to new angles.
class ViewTween {
public:
	void start(OrbitAngles from, OrbitAngles to, float seconds = 0.3f);
	void stop() { m_active = false; }
	bool active() const { return m_active; }
	/// Where the turn ends.
	OrbitAngles target() const { return m_to; }
	/// Advances by dt seconds and returns the angles for now.
	OrbitAngles step(float dt);

private:
	OrbitAngles m_from, m_to;
	float m_time = 0.f, m_duration = 0.3f;
	bool m_active = false;
};

} // namespace fx::gizmo
