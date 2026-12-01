#pragma once

// The 3D preview: an orbit camera driven by the mouse, gizmo lines for the
// selected track (its transform axes and emitter shape), and the overlay of
// stats, problems and fired events. The 3D itself is recorded by the app
// in the Viewport window's after-render callback.

#include "core/player.h"
#include "editor/view.h"
#include "render/camera.h"
#include "render/renderer3d.h"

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

	void eventFired(const FiredEvent& e, double wallTime);
	void setNow(double wallTime) { m_now = wallTime; }
	/// Gizmo lines for the selected track at the current time.
	std::vector<LineVertex> gizmos();
	/// Frames what the render list shows (or the origin when empty).
	void frame(const RenderList& list);

private:
	struct LoggedEvent {
		FiredEvent event;
		double wall = 0.0;
	};
	std::deque<LoggedEvent> m_events;
	double m_now = 0.0;
	int m_dragButton = -1;
	glm::vec2 m_last{ 0.f };
};

} // namespace fx
