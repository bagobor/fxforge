#pragma once

// A transform manipulator in the style of ImGuizmo: translate, rotate and
// scale handles kept at a constant size on screen, picked and dragged with
// the mouse. It has no GPU or UI dependency: it describes itself as 2D
// shapes in screen units for the host to draw, and works on plain values
// (position, Euler rotation in degrees, scale), so tests can drive it.
//
// The rotation convention is TransformCurves': glm::eulerAngleYXZ(y, x, z)
// with angles in degrees.

#include <glm/glm.hpp>

#include <vector>

namespace fx::gizmo {

enum class Mode { Translate, Rotate, Scale };
enum class Space { World, Local };

/// The handle under the mouse or being dragged.
enum class Part {
	None,
	MoveX, MoveY, MoveZ,		///< along an axis
	MoveYZ, MoveZX, MoveXY,		///< in a plane, named by its two axes
	MoveScreen,					///< the centre: in the plane facing the camera
	RotateX, RotateY, RotateZ,	///< around an axis
	RotateScreen,				///< around the view direction (outer ring)
	ScaleX, ScaleY, ScaleZ,
	ScaleUniform,				///< the centre
};

/// The camera and where its image is on screen.
struct Camera {
	glm::mat4 view{ 1.f };
	glm::mat4 proj{ 1.f };	///< Vulkan style is fine: Y down, depth 0..1
	glm::vec2 origin{ 0.f };	///< top-left of the viewport, screen units
	glm::vec2 size{ 1.f };	///< viewport size, screen units

	glm::vec3 eye() const;
	/// Screen position of a world point; false when it is behind the camera.
	bool project(const glm::vec3& world, glm::vec2& screen) const;
	/// A world ray through a screen point.
	void ray(glm::vec2 screen, glm::vec3& origin, glm::vec3& dir) const;
	/// World units per screen unit at the depth of a point.
	float worldPerUnit(const glm::vec3& at) const;
};

/// What the gizmo edits.
struct Transform {
	glm::vec3 position{ 0.f };
	glm::vec3 rotation{ 0.f };	///< Euler degrees, YXZ order
	glm::vec3 scale{ 1.f };
	bool operator==(const Transform&) const = default;
};

struct Snap {
	float move = 0.1f;		///< world units
	float angle = 15.f;		///< degrees
	float scale = 0.1f;		///< factor steps
};

/// 2D shapes to draw, in screen units, in order (back to front).
struct Shape {
	enum Kind { Line, Triangle, Label, Disc } kind = Line;
	glm::vec2 a{ 0.f }, b{ 0.f }, c{ 0.f };	///< a Label or a Disc is centred on a
	glm::vec4 color{ 1.f };
	float width = 1.f;				///< a Line's width, a Disc's radius
	const char* text = nullptr;		///< a Label's text (a string literal)
	glm::vec4 border{ 0.f };		///< a Disc's border, `borderWidth` wide inside its edge
	float borderWidth = 0.f;
};

/// The colour of world axis i (x red, y green, z blue).
glm::vec4 axisColor(int i);

class Gizmo {
public:
	Mode mode = Mode::Translate;
	Space space = Space::World;
	float size = 80.f;		///< axis length in screen units

	/// The handle at a screen point, or None.
	Part pick(const Camera& cam, const Transform& t, glm::vec2 mouse) const;
	/// Starts a drag if a handle is under the mouse.
	bool begin(const Camera& cam, const Transform& t, glm::vec2 mouse);
	/// The transform for the mouse at `mouse`, from the one at begin().
	/// With `snap`, moves, angles and scale factors go in snap steps.
	Transform drag(const Camera& cam, glm::vec2 mouse, const Snap* snap = nullptr);
	void end() { m_active = Part::None; }

	bool dragging() const { return m_active != Part::None; }
	Part active() const { return m_active; }
	/// The mode and space in effect: the ones a drag began with while it
	/// lasts (switching mid-drag takes effect after it), else the fields.
	Mode activeMode() const { return dragging() ? m_mode : mode; }
	Space activeSpace() const { return dragging() ? m_space : space; }
	/// Highlights a handle (the one under the mouse when not dragging).
	void setHot(Part p) { m_hot = p; }

	/// The handles for the current mode.
	std::vector<Shape> shapes(const Camera& cam, const Transform& t) const;

	/// A short text for the drag in progress ("x +0.40", "45°", ...).
	const char* readout() const { return m_readout; }

private:
	struct Frame;
	Frame frameOf(const Camera& cam, const Transform& t) const;

	Part m_active = Part::None;
	Part m_hot = Part::None;
	Mode m_mode = Mode::Translate;	///< at begin()
	Space m_space = Space::World;
	Transform m_start;
	glm::vec3 m_grab{ 0.f };		///< world point grabbed
	glm::vec2 m_grabMouse{ 0.f };
	glm::vec3 m_axis{ 0.f };		///< world axis of the active handle
	glm::vec3 m_normal{ 0.f };		///< plane used by the drag
	glm::vec2 m_tangent{ 0.f };		///< screen direction of positive rotation
	float m_axisLength = 1.f;		///< world length of the axes at begin()
	char m_readout[64] = {};
};

// ---- maths, exposed for tests -----------------------------------------------

/// Rotation matrix of Euler degrees in YXZ order.
glm::mat3 rotationMatrix(const glm::vec3& eulerDeg);
/// Euler degrees (YXZ) for a rotation, picked closest to `near` (which of
/// the two solutions, and each angle unwrapped by whole turns), so values
/// keep counting past 180 while dragging.
glm::vec3 eulerFrom(const glm::mat3& r, const glm::vec3& nearDeg);
/// Where a ray meets a plane; false when parallel or behind.
bool rayPlane(const glm::vec3& ro, const glm::vec3& rd, const glm::vec3& p, const glm::vec3& n, glm::vec3& hit);
/// The parameter t of the point lo + ld * t nearest to the ray (ro, rd).
/// ld need not be unit length, so t can be in the line's own units.
/// Returns false when the line runs along the ray.
bool closestOnLine(const glm::vec3& ro, const glm::vec3& rd, const glm::vec3& lo, const glm::vec3& ld, float& t);
/// Distance from p to the segment ab.
float segmentDistance(glm::vec2 p, glm::vec2 a, glm::vec2 b);
/// v rounded to a multiple of step (step <= 0 returns v).
float snapTo(float v, float step);

} // namespace fx::gizmo
