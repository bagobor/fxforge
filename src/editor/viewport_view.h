#pragma once

// The 3D preview: an orbit camera driven by the mouse, the view gizmo
// (axis balls that snap the view, zoom and pan buttons), the selected
// track's transform gizmo (move / rotate / scale handles) and emitter
// shape handles, and the overlay of stats, problems and fired events. The 3D itself is
// recorded by the app in the Viewport window's after-render callback; the
// gizmo is drawn in the overlay, over the 3D.

#include "core/gizmo.h"
#include "core/view_gizmo.h"
#include "core/player.h"
#include "editor/view.h"
#include "render/camera.h"
#include "render/line_vertex.h"

#include <deque>

namespace fx {

struct ViewportStats {
	float fps = 0.f;
	size_t particles = 0;
	size_t drawCalls = 0;
	std::vector<std::string> problems;
};

class ViewportView : public View {
public:
	using View::View;

	OrbitCamera camera;
	bool showGrid = true;
	ViewportStats stats;

	/// The overlay (drawn from the overlay window, above the 3D).
	void draw(Painter& p, const Box& area) override;
	void mouseDown(const MouseEvent& e) override;
	void mouseDrag(const MouseEvent& e) override;
	void mouseUp(const MouseEvent& e) override;
	void wheel(glm::vec2 pos, float delta, const Modifiers& mods) override;
	/// The mouse position, for hover highlights.
	void setMouse(glm::vec2 pos) { m_mouse = pos; }

	/// Advances the view gizmo's camera turn.
	void update(float dt);
	/// Leaves the camera where it is, in the middle of an eased turn too.
	void stopTurn() { m_tween.stop(); }
	/// Turns the camera to look from an axis (eased).
	void lookFrom(gizmo::ViewAxis axis);

	gizmo::ViewGizmo viewGizmo;
	gizmo::Gizmo gizmo;
	/// Snap moves, angles and scale while dragging (holding cmd/ctrl flips it).
	bool snap = false;
	gizmo::Snap snapSteps;

	/// True while something here moves without input: a camera turn or a
	/// fired event fading out.
	bool animating() const;
	void eventFired(const FiredEvent& e, double wallTime);
	void setNow(double wallTime) { m_now = wallTime; }
	/// 3D lines for the selected track's emitter shape at the current time.
	std::vector<LineVertex> gizmos();
	/// Frames what the render list shows (or the origin when empty).
	void frame(const RenderList& list);

private:
	struct LoggedEvent {
		FiredEvent event;
		double wall = 0.0;
	};
	std::deque<LoggedEvent> m_events;
	/// A draggable point on an emitter shape: a value set by sliding along
	/// a line in the track's local space.
	struct ShapeHandle {
		std::string prop;		///< property id, e.g. "emitter.radius"
		int component = 0;
		glm::vec3 origin{ 0.f };	///< local
		glm::vec3 dir{ 1.f, 0.f, 0.f };	///< local
		float param = 0.f;		///< where the handle is along dir
		bool angle = false;		///< cone angle: atan(param - base) in degrees
		float base = 0.f;
		float scale = 1.f;		///< value = param * scale (lengths)
	};
	enum class Drag { None, Camera, Gizmo, Shape, Button, ViewBall, ViewOrbit, ViewZoom, ViewPan };

	gizmo::Camera gizmoCamera() const;
	/// The selected track, if it has a transform.
	Track* transformTrack();
	gizmo::Transform transformOf(Track& t);
	void setTransform(const gizmo::Transform& t);
	std::vector<ShapeHandle> shapeHandles(Track& t);
	int pickShape(Track& t, glm::vec2 mouse);
	bool dragShape(glm::vec2 mouse, bool snapping);
	/// Mode buttons in the overlay: Move, Rotate, Scale, World/Local, Snap.
	std::vector<Box> buttonBoxes() const;
	void pressButton(int i);
	gizmo::OrbitAngles orbitAngles() const { return { camera.yaw, camera.pitch }; }
	/// Where the camera is headed: the turn's end while one runs, else now.
	gizmo::OrbitAngles viewGoal() const;
	/// The mode button under the mouse, or -1 (none without a transform track).
	int pickModeButton(glm::vec2 mouse);
	void turnTo(gizmo::OrbitAngles a);
	/// The zoom (0) and pan (1) buttons under the view gizmo, as circles.
	glm::vec2 viewButton(int i) const;
	int pickViewButton(glm::vec2 mouse) const;
	void drawViewGizmo(Painter& p);

	double m_now = 0.0;
	int m_dragButton = -1;
	Drag m_drag = Drag::None;
	glm::vec2 m_last{ 0.f };
	glm::vec2 m_mouse{ -1e6f };
	ShapeHandle m_shape;		///< being dragged
	float m_shapeGrab = 0.f;	///< line parameter grabbed
	Box m_buttonRow;			///< laid out by draw()
	float m_buttonW[5] = { 64.f, 72.f, 64.f, 68.f, 60.f };	///< fitted to the labels by draw()
	glm::vec2 m_viewCenter{ -1e6f };	///< laid out by draw()
	gizmo::ViewTween m_tween;
	gizmo::ViewAxis m_pressAxis = gizmo::ViewAxis::None;
	glm::vec2 m_pressPos{ 0.f };
};

} // namespace fx
