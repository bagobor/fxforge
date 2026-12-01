#include <doctest/doctest.h>

#include "core/model.h"

using namespace fx;

static const std::string kModels = std::string(FXFORGE_SAMPLES_DIR) + "/models/";

TEST_CASE("a skinned glTF loads with its clips")
{
	Model m;
	std::string error;
	REQUIRE_MESSAGE(m.load(kModels + "tentacle.glb", error), error);
	CHECK(m.meshes.size() == 1);
	CHECK(m.skins.size() == 1);
	CHECK(m.skins[0].joints.size() == 5);
	REQUIRE(m.animations.size() == 2);
	CHECK(m.findAnimation("wave") == 0);
	CHECK(m.findAnimation("curl") == 1);
	CHECK(m.animations[0].duration == doctest::Approx(2.f));
	CHECK(m.boundsMax.y == doctest::Approx(2.05f));
	CHECK(m.meshes[0].primitives[0].skinned);

	// The rest pose gives identity joint matrices (bind pose).
	std::vector<glm::mat4> g, joints;
	m.globals(m.restPose(), g);
	int meshNode = -1;
	for (size_t i = 0; i < m.nodes.size(); ++i)
		if (m.nodes[i].mesh >= 0) meshNode = int(i);
	m.jointMatrices(0, meshNode, g, joints);
	REQUIRE(joints.size() == 5);
	for (const auto& j : joints)
		for (int c = 0; c < 4; ++c)
			for (int r = 0; r < 4; ++r) CHECK(j[c][r] == doctest::Approx(c == r ? 1.f : 0.f));
}

TEST_CASE("clips sample and blend")
{
	Model m;
	std::string error;
	REQUIRE(m.load(kModels + "tentacle.glb", error));
	const int joint1 = m.skins[0].joints[1];
	auto wave = m.restPose();
	m.sample(0, 0.5f, wave);
	auto curl = m.restPose();
	m.sample(1, 0.75f, curl);
	CHECK(wave[size_t(joint1)].r != m.nodes[size_t(joint1)].rest.r);
	auto half = wave;
	Model::blend(half, curl, 0.5f);
	const float a = glm::angle(glm::inverse(wave[size_t(joint1)].r) * half[size_t(joint1)].r);
	const float b = glm::angle(glm::inverse(half[size_t(joint1)].r) * curl[size_t(joint1)].r);
	CHECK(a == doctest::Approx(b).epsilon(0.01));
	auto none = wave;
	Model::blend(none, curl, 0.f);
	CHECK(none[size_t(joint1)].r == wave[size_t(joint1)].r);
}

TEST_CASE("static models: hierarchy, scale animation and bounds")
{
	Model m;
	std::string error;
	REQUIRE(m.load(kModels + "crystal.glb", error));
	CHECK(m.nodes.size() == 4);
	CHECK(m.roots.size() == 1);
	CHECK(m.findAnimation("pulse") == 1);
	auto pose = m.restPose();
	m.sample(1, 0.25f, pose);
	CHECK(pose[size_t(m.roots[0])].s.x == doctest::Approx(1.12f));
	CHECK(m.boundsMin.y < 0.f);
	CHECK_FALSE(m.load(kModels + "missing.glb", error));
	CHECK_FALSE(error.empty());
}
