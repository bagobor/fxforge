#include <doctest/doctest.h>

#include "core/gizmo.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <string>

using namespace fx::gizmo;

namespace {

Camera makeCamera(glm::vec3 eye, glm::vec3 target = glm::vec3(0.f))
{
	Camera c;
	c.view = glm::lookAt(eye, target, glm::vec3(0.f, 1.f, 0.f));
	c.proj = glm::perspective(glm::radians(45.f), 800.f / 600.f, 0.05f, 500.f);
	c.proj[1][1] *= -1.f;	// Vulkan, as the editor's camera
	c.origin = { 100.f, 50.f };
	c.size = { 800.f, 600.f };
	return c;
}

glm::vec2 screenOf(const Camera& c, glm::vec3 w)
{
	glm::vec2 s(0.f);
	REQUIRE(c.project(w, s));
	return s;
}

bool near(const glm::vec3& a, const glm::vec3& b, float eps)
{
	return glm::all(glm::lessThanEqual(glm::abs(a - b), glm::vec3(eps)));
}

bool sameRotation(const glm::vec3& a, const glm::vec3& b)
{
	const glm::mat3 ra = rotationMatrix(a), rb = rotationMatrix(b);
	for (int i = 0; i < 3; ++i)
		if (!near(ra[i], rb[i], 1e-4f)) return false;
	return true;
}

} // namespace

TEST_CASE("gizmo camera rays go back through projected points")
{
	const Camera cam = makeCamera({ 3.f, 4.f, 9.f });
	const glm::vec3 w{ 0.7f, -0.3f, 1.2f };
	const glm::vec2 s = screenOf(cam, w);
	glm::vec3 o, d;
	cam.ray(s, o, d);
	const glm::vec3 closest = o + d * glm::dot(w - o, d);
	CHECK(glm::distance(closest, w) < 1e-3f);
	CHECK(glm::distance(screenOf(cam, glm::vec3(0.f)), glm::vec2(500.f, 350.f)) < 1e-3f);
}

TEST_CASE("the point of a line nearest a ray is in the line's own units")
{
	const Camera cam = makeCamera({ 1.f, 5.f, 6.f });
	// a line along x with direction length 2: local units are half a world unit
	const glm::vec3 lo{ 0.f, 1.f, 0.f }, ld{ 2.f, 0.f, 0.f };
	glm::vec3 o, d;
	cam.ray(screenOf(cam, lo + glm::vec3(1.5f, 0.f, 0.f)), o, d);
	float t = 0.f;
	REQUIRE(closestOnLine(o, d, lo, ld, t));
	CHECK(t == doctest::Approx(0.75f).epsilon(1e-3));
	CHECK_FALSE(closestOnLine(o, d, o, d * 3.f, t));
}

TEST_CASE("Euler angles round trip and keep counting past a turn")
{
	const glm::vec3 cases[] = { { 10.f, 20.f, 30.f }, { -80.f, 170.f, 5.f }, { 89.f, 45.f, -45.f }, { 0.f, 0.f, 0.f } };
	for (const glm::vec3& e : cases) {
		const glm::vec3 back = eulerFrom(rotationMatrix(e), e);
		CHECK(near(back, e, 1e-2f));
	}
	// near 360 the result stays near 360 instead of jumping to 10
	const glm::vec3 r = eulerFrom(rotationMatrix({ 0.f, 370.f, 0.f }), { 0.f, 355.f, 0.f });
	CHECK(r.y == doctest::Approx(370.f).epsilon(1e-3));
	// the other pitch solution is still the same rotation
	const glm::vec3 flipped = eulerFrom(rotationMatrix({ 120.f, 30.f, 0.f }), { 120.f, 30.f, 0.f });
	CHECK(sameRotation(flipped, { 120.f, 30.f, 0.f }));
	CHECK(near(flipped, { 120.f, 30.f, 0.f }, 1e-2f));
}

TEST_CASE("dragging the x arrow moves along x by the distance under the mouse")
{
	const Camera cam = makeCamera({ 2.f, 3.f, 8.f });
	Gizmo g;
	const Transform t{ { 0.f, 0.f, 0.f }, {}, glm::vec3(1.f) };
	const float len = g.size * cam.worldPerUnit(t.position);
	const glm::vec2 grab = screenOf(cam, { len * 0.6f, 0.f, 0.f });
	CHECK(g.pick(cam, t, grab) == Part::MoveX);
	REQUIRE(g.begin(cam, t, grab));
	const Transform moved = g.drag(cam, screenOf(cam, { len * 0.6f + 1.f, 0.f, 0.f }));
	CHECK(near(moved.position, { 1.f, 0.f, 0.f }, 1e-3f));

	const Snap snap;
	const Transform snapped = g.drag(cam, screenOf(cam, { len * 0.6f + 0.37f, 0.f, 0.f }), &snap);
	CHECK(near(snapped.position, { 0.4f, 0.f, 0.f }, 1e-4f));
	g.end();
	CHECK_FALSE(g.dragging());
}

TEST_CASE("local space moves along the rotated axis")
{
	const Camera cam = makeCamera({ 6.f, 4.f, 6.f });
	Gizmo g;
	g.space = Space::Local;
	const Transform t{ { 0.f, 1.f, 0.f }, { 0.f, 90.f, 0.f }, glm::vec3(1.f) };
	// local x is world -z after 90 degrees around y
	const float len = g.size * cam.worldPerUnit(t.position);
	const glm::vec3 axis{ 0.f, 0.f, -1.f };
	const glm::vec2 grab = screenOf(cam, t.position + axis * (len * 0.6f));
	REQUIRE(g.pick(cam, t, grab) == Part::MoveX);
	REQUIRE(g.begin(cam, t, grab));
	const Transform moved = g.drag(cam, screenOf(cam, t.position + axis * (len * 0.6f + 0.5f)));
	CHECK(near(moved.position, t.position + axis * 0.5f, 1e-3f));
	CHECK(moved.rotation == t.rotation);
}

TEST_CASE("dragging a plane square moves in that plane only")
{
	const Camera cam = makeCamera({ 4.f, 6.f, 5.f });
	Gizmo g;
	const Transform t{};
	const float len = g.size * cam.worldPerUnit(t.position);
	// the XZ square (normal y) sits between the x and z arrows
	const glm::vec3 inSquare{ len * 0.3f, 0.f, len * 0.3f };
	const glm::vec2 grab = screenOf(cam, inSquare);
	REQUIRE(g.pick(cam, t, grab) == Part::MoveZX);
	REQUIRE(g.begin(cam, t, grab));
	const Transform moved = g.drag(cam, screenOf(cam, inSquare + glm::vec3(0.5f, 0.f, -0.25f)));
	CHECK(near(moved.position, { 0.5f, 0.f, -0.25f }, 1e-3f));
}

TEST_CASE("switching mode or space mid-drag waits for the drag to end")
{
	const Camera cam = makeCamera({ 4.f, 6.f, 5.f });
	Gizmo g;
	Transform t{};
	t.rotation = { 0.f, 45.f, 0.f };
	const float len = g.size * cam.worldPerUnit(t.position);
	const glm::vec3 inSquare{ len * 0.3f, 0.f, len * 0.3f };
	const glm::vec2 grab = screenOf(cam, inSquare);
	REQUIRE(g.pick(cam, t, grab) == Part::MoveZX);
	REQUIRE(g.begin(cam, t, grab));
	g.space = Space::Local;
	g.mode = Mode::Rotate;
	CHECK(g.activeMode() == Mode::Translate);
	CHECK(g.activeSpace() == Space::World);
	const Transform moved = g.drag(cam, screenOf(cam, inSquare + glm::vec3(0.5f, 0.f, -0.25f)));
	CHECK(near(moved.position, { 0.5f, 0.f, -0.25f }, 1e-3f));
	g.end();
	CHECK(g.activeMode() == Mode::Rotate);
	CHECK(g.activeSpace() == Space::Local);
}

TEST_CASE("dragging the y ring rotates around y")
{
	const Camera cam = makeCamera({ 0.f, 6.f, 6.f });
	Gizmo g;
	g.mode = Mode::Rotate;
	const Transform t{};
	const float r = g.size * cam.worldPerUnit(t.position) * 0.9f;
	// Ry(a) * (1,0,0) = (cos a, 0, -sin a)
	auto ringAt = [&](float deg) {
		const float a = glm::radians(deg);
		return glm::vec3(std::cos(a), 0.f, -std::sin(a)) * r;
	};
	const glm::vec2 grab = screenOf(cam, ringAt(-45.f));
	REQUIRE(g.pick(cam, t, grab) == Part::RotateY);
	REQUIRE(g.begin(cam, t, grab));
	const Transform turned = g.drag(cam, screenOf(cam, ringAt(40.f)));
	CHECK(turned.rotation.y == doctest::Approx(85.f).epsilon(1e-3));
	CHECK(std::abs(turned.rotation.x) < 1e-3f);
	CHECK(std::abs(turned.rotation.z) < 1e-3f);

	const Snap snap;
	const Transform snapped = g.drag(cam, screenOf(cam, ringAt(40.f)), &snap);
	CHECK(snapped.rotation.y == doctest::Approx(90.f).epsilon(1e-3));
	CHECK(std::string(g.readout()) == "y +90.0 deg");
}

TEST_CASE("rotating in local space turns around the object's own axis")
{
	const Camera cam = makeCamera({ 5.f, 5.f, 5.f });
	Gizmo g;
	g.mode = Mode::Rotate;
	g.space = Space::Local;
	const Transform t{ {}, { 0.f, 0.f, 90.f }, glm::vec3(1.f) };
	// local y is world -x after 90 degrees around z; its ring is in the world YZ plane
	const float r = g.size * cam.worldPerUnit(t.position) * 0.9f;
	auto ringAt = [&](float deg) {
		const float a = glm::radians(deg);
		return glm::vec3(0.f, std::cos(a), std::sin(a)) * r;
	};
	const glm::vec2 grab = screenOf(cam, ringAt(20.f));
	REQUIRE(g.pick(cam, t, grab) == Part::RotateY);
	REQUIRE(g.begin(cam, t, grab));
	const Transform turned = g.drag(cam, screenOf(cam, ringAt(50.f)));
	// the result is the start rotation followed by a turn around its local y
	const glm::mat3 expect = rotationMatrix(t.rotation)
		* glm::mat3(glm::rotate(glm::mat4(1.f), glm::radians(-30.f), glm::vec3(0.f, 1.f, 0.f)));
	const glm::mat3 got = rotationMatrix(turned.rotation);
	for (int i = 0; i < 3; ++i)
		CHECK(near(got[i], expect[i], 1e-3f));
}

TEST_CASE("scale handles scale one axis or all of them")
{
	const Camera cam = makeCamera({ 3.f, 2.f, 7.f });
	Gizmo g;
	g.mode = Mode::Scale;
	g.space = Space::World;		// scale ignores this: it is always local
	const Transform t{ {}, { 0.f, 0.f, 0.f }, { 2.f, 1.f, 1.f } };
	const float len = g.size * cam.worldPerUnit(t.position);
	const glm::vec2 grab = screenOf(cam, { len, 0.f, 0.f });
	REQUIRE(g.pick(cam, t, grab) == Part::ScaleX);
	REQUIRE(g.begin(cam, t, grab));
	const Transform doubled = g.drag(cam, screenOf(cam, { 2.f * len, 0.f, 0.f }));
	CHECK(doubled.scale.x == doctest::Approx(4.f).epsilon(1e-3));
	CHECK(doubled.scale.y == 1.f);
	g.end();

	const glm::vec2 c = screenOf(cam, t.position);
	REQUIRE(g.pick(cam, t, c) == Part::ScaleUniform);
	REQUIRE(g.begin(cam, t, c));
	const Transform bigger = g.drag(cam, c + glm::vec2(g.size * 0.5f, 0.f));
	CHECK(near(bigger.scale, t.scale * 1.5f, 1e-4f));
}

TEST_CASE("nothing is picked away from the handles, and shapes follow the mode")
{
	const Camera cam = makeCamera({ 3.f, 2.f, 7.f });
	Gizmo g;
	const Transform t{};
	CHECK(g.pick(cam, t, { 120.f, 70.f }) == Part::None);
	CHECK_FALSE(g.begin(cam, t, { 120.f, 70.f }));
	const size_t move = g.shapes(cam, t).size();
	g.mode = Mode::Rotate;
	const size_t rotate = g.shapes(cam, t).size();
	CHECK(move > 0);
	CHECK(rotate > move);

	// behind the camera: nothing to draw or pick
	const Transform behind{ { 0.f, 0.f, 20.f }, {}, glm::vec3(1.f) };
	CHECK(g.shapes(cam, behind).empty());
	CHECK(g.pick(cam, behind, { 500.f, 350.f }) == Part::None);
}
