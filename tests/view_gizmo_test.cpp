#include <doctest/doctest.h>

#include "core/view_gizmo.h"
#include "render/camera.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <string>

using namespace fx::gizmo;

namespace {

constexpr ViewAxis kAll[] = { ViewAxis::PosX, ViewAxis::NegX, ViewAxis::PosY, ViewAxis::NegY, ViewAxis::PosZ, ViewAxis::NegZ };

glm::mat4 viewFrom(OrbitAngles a)
{
	fx::OrbitCamera cam;
	cam.target = glm::vec3(0.f);
	cam.yaw = a.yaw;
	cam.pitch = a.pitch;
	return cam.view();
}

} // namespace

TEST_CASE("orbit directions match the editor's orbit camera")
{
	for (OrbitAngles a : { OrbitAngles{ 35.f, 22.f }, OrbitAngles{ -120.f, -40.f }, OrbitAngles{ 400.f, 80.f } }) {
		fx::OrbitCamera cam;
		cam.target = glm::vec3(0.f);
		cam.distance = 1.f;
		cam.yaw = a.yaw;
		cam.pitch = a.pitch;
		CHECK(glm::distance(cam.position(), orbitDirection(a)) < 1e-5f);
	}
}

TEST_CASE("each axis view looks from that axis")
{
	for (ViewAxis ax : kAll) {
		const OrbitAngles a = axisView(ax, { 20.f, 10.f });
		CHECK(glm::dot(orbitDirection(a), axisDirection(ax)) > std::cos(glm::radians(0.2f)));
		CHECK(currentAxis(a) == ax);
		CHECK(opposite(opposite(ax)) == ax);
		CHECK(axisDirection(opposite(ax)) == -axisDirection(ax));
	}
	CHECK(currentAxis({ 35.f, 22.f }) == ViewAxis::None);
}

TEST_CASE("axis views take the short way round")
{
	// from yaw 350 the front view is at 360, not back at 0
	CHECK(axisView(ViewAxis::PosZ, { 350.f, 5.f }).yaw == doctest::Approx(360.f));
	CHECK(axisView(ViewAxis::NegZ, { -170.f, 0.f }).yaw == doctest::Approx(-180.f));
	CHECK(axisView(ViewAxis::NegX, { 200.f, 0.f }).yaw == doctest::Approx(270.f));
	// top and bottom keep the nearest quarter turn
	const OrbitAngles top = axisView(ViewAxis::PosY, { 100.f, 30.f });
	CHECK(top.yaw == doctest::Approx(90.f));
	CHECK(top.pitch == doctest::Approx(kMaxPitch));
	CHECK(unwrapNear(10.f, 725.f) == doctest::Approx(730.f));
}

TEST_CASE("clicking the axis you look from flips to the other side")
{
	const OrbitAngles right = axisView(ViewAxis::PosX, { 0.f, 0.f });
	CHECK(currentAxis(clickTarget(ViewAxis::PosX, right)) == ViewAxis::NegX);
	CHECK(currentAxis(clickTarget(ViewAxis::PosY, right)) == ViewAxis::PosY);
	const OrbitAngles top = axisView(ViewAxis::PosY, right);
	CHECK(currentAxis(clickTarget(ViewAxis::PosY, top)) == ViewAxis::NegY);
}

TEST_CASE("the widget turns with the camera and picks the front ball")
{
	ViewGizmo g;
	const glm::vec2 c{ 300.f, 200.f };
	// looking from +z: x points right, y up (screen y is down), z at us
	const glm::mat4 v = viewFrom({ 0.f, 0.f });
	CHECK(glm::distance(g.ballAt(v, c, ViewAxis::PosX), c + glm::vec2(g.radius, 0.f)) < 1e-3f);
	CHECK(glm::distance(g.ballAt(v, c, ViewAxis::PosY), c - glm::vec2(0.f, g.radius)) < 1e-3f);
	float front = 0.f, back = 0.f;
	g.ballAt(v, c, ViewAxis::PosZ, &front);
	g.ballAt(v, c, ViewAxis::NegZ, &back);
	CHECK(front > back);

	// +z and -z are both on the centre: the nearer one wins
	CHECK(g.pick(v, c, c) == ViewGizmo::Pick{ ViewGizmo::Pick::Axis, ViewAxis::PosZ });
	CHECK(g.pick(v, c, c + glm::vec2(g.radius, 2.f)) == ViewGizmo::Pick{ ViewGizmo::Pick::Axis, ViewAxis::PosX });
	CHECK(g.pick(v, c, c - glm::vec2(g.radius, 0.f)) == ViewGizmo::Pick{ ViewGizmo::Pick::Axis, ViewAxis::NegX });
	CHECK(g.pick(v, c, c + glm::vec2(g.radius * 0.5f)).hit == ViewGizmo::Pick::Body);
	CHECK(g.pick(v, c, c + glm::vec2(g.radius * 3.f)).hit == ViewGizmo::Pick::None);

	// from the right, +x is the one on the centre
	const glm::mat4 r = viewFrom(axisView(ViewAxis::PosX, {}));
	CHECK(g.pick(r, c, c).axis == ViewAxis::PosX);
}

TEST_CASE("the widget labels the positive balls, and the hot negative one")
{
	ViewGizmo g;
	const glm::mat4 v = viewFrom({ 35.f, 22.f });
	auto labels = [&](ViewGizmo::Pick hot) {
		std::string all;
		for (const Shape& s : g.shapes(v, { 0.f, 0.f }, hot, false))
			if (s.kind == Shape::Label) all += std::string(s.text) + " ";
		return all;
	};
	const std::string plain = labels({});
	CHECK(plain.find("X ") != std::string::npos);
	CHECK(plain.find("-X") == std::string::npos);
	CHECK(labels({ ViewGizmo::Pick::Axis, ViewAxis::NegX }).find("-X") != std::string::npos);
	// the backdrop is only there on hover
	CHECK(g.shapes(v, {}, {}, true).size() > g.shapes(v, {}, {}, false).size());
}

TEST_CASE("view tweens ease to the target and stop")
{
	ViewTween t;
	CHECK_FALSE(t.active());
	t.start({ 0.f, 0.f }, { 90.f, 40.f }, 0.4f);
	REQUIRE(t.active());
	const OrbitAngles half = t.step(0.2f);
	CHECK(half.yaw == doctest::Approx(45.f));
	CHECK(half.pitch == doctest::Approx(20.f));
	CHECK(t.active());
	const OrbitAngles end = t.step(1.f);
	CHECK(end.yaw == doctest::Approx(90.f));
	CHECK(end.pitch == doctest::Approx(40.f));
	CHECK_FALSE(t.active());
}

TEST_CASE("a second click during the turn flips from where the turn ends")
{
	// the editor passes the tween's target while it runs
	ViewTween t;
	const OrbitAngles start{ 35.f, 22.f };
	t.start(start, clickTarget(ViewAxis::PosX, start));
	const OrbitAngles mid = t.step(0.1f);
	CHECK(currentAxis(mid) == ViewAxis::None);
	CHECK(currentAxis(clickTarget(ViewAxis::PosX, t.target())) == ViewAxis::NegX);
}
