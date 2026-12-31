// The shader packages compiled into the editor hold what Renderer3D and the
// vsd backend ask for by name. No GPU: the editor checks the same at run time.
#include <doctest/doctest.h>

#include <sfx/package.h>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "blit_sfxpkg.h"
#include "fluid_sfxpkg.h"
#include "fx_sfxpkg.h"
#include "fx_single_sfxpkg.h"
#include "glow_sfxpkg.h"
#include "sim_sfxpkg.h"

namespace {

sfx::Package load(const unsigned char* bytes, size_t size)
{
	std::string error;
	std::optional<sfx::Package> p = sfx::Package::fromMemory(
		std::span(reinterpret_cast<const std::byte*>(bytes), size), &error);
	INFO(error);
	REQUIRE(p);
	return std::move(*p);
}

// renderer3d.cpp's MeshPush and ParticlePush, and Vulkan's guaranteed minimum.
constexpr uint32_t kPushBytes = 128;

void checkFx(const sfx::Package& pkg, bool multiview)
{
	for (const char* t : { "line", "mesh", "particle", "particleMesh", "ribbon", "decal", "light", "floor", "meshShadow", "particleMeshShadow" }) {
		INFO(t);
		CHECK(pkg.findPass(t));
	}
	for (const char* t : { "meshShadowMV", "particleMeshShadowMV" }) {
		INFO(t);
		CHECK((pkg.findPass(t) != nullptr) == multiview);
	}
	const sfx::PassRec* mesh = pkg.findPass("mesh");
	REQUIRE(mesh);
	REQUIRE(mesh->pushConstantBlock != sfx::kNone);
	const sfx::BlockRec& push = pkg.blocks()[mesh->pushConstantBlock];
	CHECK(push.size[size_t(sfx::Target::SpirV)] == kPushBytes);
}

} // namespace

TEST_CASE("fx.sfxpkg has every technique, the multiview shadow casters included")
{
	checkFx(load(fx_sfxpkg, fx_sfxpkg_size), true);
}

TEST_CASE("fx_single.sfxpkg has every technique but the multiview shadow casters")
{
	checkFx(load(fx_single_sfxpkg, fx_single_sfxpkg_size), false);
}

TEST_CASE("blit.sfxpkg has the blit")
{
	const sfx::Package pkg = load(blit_sfxpkg, blit_sfxpkg_size);
	CHECK(pkg.findPass("blit"));
}

TEST_CASE("fluid.sfxpkg has every step of the liquid surface")
{
	const sfx::Package pkg = load(fluid_sfxpkg, fluid_sfxpkg_size);
	for (const char* t : { "tiles", "thickness", "depth", "smooth", "soften", "surface" }) {
		INFO(t);
		CHECK(pkg.findPass(t));
	}
	const sfx::PassRec* balls = pkg.findPass("thickness");
	REQUIRE(balls);
	REQUIRE(balls->pushConstantBlock != sfx::kNone);
	// fluid_surface.cpp's FluidPush
	CHECK(pkg.blocks()[balls->pushConstantBlock].size[size_t(sfx::Target::SpirV)] == 32);
}

TEST_CASE("sim.sfxpkg has every step of the particle solver")
{
	const sfx::Package pkg = load(sim_sfxpkg, sim_sfxpkg_size);
	for (const char* p : { "clear", "predict", "sumBlocks", "placeBlocks", "placeCells", "scatter", "sortCells",
			 "density", "spread", "contacts", "apply", "speed", "touch", "settle", "spawn", "file", "look" }) {
		INFO(p);
		const sfx::PassRec* pass = pkg.findPass("sim", p);
		REQUIRE(pass);
		REQUIRE(pass->pushConstantBlock != sfx::kNone);
		// gpu_particles.cpp's Push
		CHECK(pkg.blocks()[pass->pushConstantBlock].size[size_t(sfx::Target::SpirV)] == 16);
	}
}

TEST_CASE("glow.sfxpkg has the passes GlowView draws")
{
	const sfx::Package pkg = load(glow_sfxpkg, glow_sfxpkg_size);
	for (const char* t : { "under", "bright", "down", "up", "composite" }) {
		INFO(t);
		CHECK(pkg.findPass(t));
	}
}
