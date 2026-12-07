#include <doctest/doctest.h>

#include "core/curve.h"

using namespace fx;

TEST_CASE("a curve without keys returns its constant")
{
	FloatCurve c(2.5f);
	CHECK_FALSE(c.animated());
	CHECK(c.eval(-1.f) == 2.5f);
	CHECK(c.eval(100.f) == 2.5f);
}

TEST_CASE("linear and step keys")
{
	FloatCurve c;
	c.keys = { { 0.f, 0.f, Interp::Linear }, { 1.f, 10.f, Interp::Step }, { 2.f, 20.f, Interp::Linear } };
	CHECK(c.eval(-1.f) == 0.f);
	CHECK(c.eval(0.5f) == doctest::Approx(5.f));
	CHECK(c.eval(1.5f) == 10.f);	// step holds the value
	CHECK(c.eval(3.f) == 20.f);
}

TEST_CASE("smooth keys pass through their values")
{
	Vec3Curve c;
	c.keys = { { 0.f, glm::vec3(0.f), Interp::Smooth }, { 1.f, glm::vec3(1.f, 2.f, 3.f), Interp::Smooth },
		{ 3.f, glm::vec3(0.f), Interp::Smooth } };
	CHECK(c.eval(1.f).y == doctest::Approx(2.f));
	const glm::vec3 mid = c.eval(0.5f);
	CHECK(mid.x > 0.f);
	CHECK(mid.x < 1.f);
}

TEST_CASE("setKey replaces or inserts in order")
{
	FloatCurve c;
	CHECK(c.setKey(1.f, 1.f) == 0);
	CHECK(c.setKey(0.f, 5.f) == 0);
	CHECK(c.setKey(2.f, 3.f) == 2);
	CHECK(c.setKey(1.f + 1e-5f, 7.f) == 1);	// replaces
	REQUIRE(c.keys.size() == 3);
	CHECK(c.keys[1].value == 7.f);
	c.keys[0].time = 5.f;
	CHECK(c.sort(0) == 2);
	c.flatten(1.f);
	CHECK_FALSE(c.animated());
	CHECK(c.constant == 7.f);
}

TEST_CASE("integral: the area under the curve from time 0")
{
	CHECK(FloatCurve(2.f).integral(1.5f) == doctest::Approx(3.f));
	CHECK(FloatCurve(2.f).integral(-1.f) == doctest::Approx(-2.f));

	FloatCurve ramp;
	ramp.keys = { { 0.f, 0.f, Interp::Linear }, { 1.f, 2.f, Interp::Linear } };
	CHECK(ramp.integral(0.f) == 0.f);
	CHECK(ramp.integral(0.5f) == doctest::Approx(0.25f));
	CHECK(ramp.integral(1.f) == doctest::Approx(1.f));
	CHECK(ramp.integral(3.f) == doctest::Approx(5.f));	// holds the last value

	// the first value holds before the first key; a step holds to the next one
	FloatCurve steps;
	steps.keys = { { 1.f, 1.f, Interp::Step }, { 2.f, 4.f, Interp::Linear } };
	CHECK(steps.integral(0.5f) == doctest::Approx(0.5f));
	CHECK(steps.integral(2.f) == doctest::Approx(2.f));
	CHECK(steps.integral(2.5f) == doctest::Approx(4.f));

	// smooth segments, against a fine sum
	FloatCurve smooth;
	smooth.keys = { { 0.f, 1.f, Interp::Smooth }, { 0.4f, 3.f, Interp::Smooth }, { 1.5f, -2.f, Interp::Smooth },
		{ 2.f, 0.5f, Interp::Linear } };
	const int n = 20000;
	const float end = 2.3f;
	double sum = 0.0;
	for (int i = 0; i < n; ++i) sum += smooth.eval((float(i) + 0.5f) * end / float(n)) * (end / float(n));
	CHECK(smooth.integral(end) == doctest::Approx(sum).epsilon(0.0001));
}
