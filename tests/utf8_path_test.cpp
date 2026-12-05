#include <doctest/doctest.h>

#include "core/assets.h"
#include "core/serialize.h"

#include <filesystem>
#include <string>

// FX Forge passes paths around as UTF-8 std::strings: the file dialogs, GLFW
// and gamegui give them so. On Windows these pass only with UTF-8 as the
// process's code page (cmake/utf8.manifest); elsewhere narrow strings are
// UTF-8 already.

namespace fs = std::filesystem;
using namespace fx;

namespace {

/// The UTF-8 bytes of a path, built without the narrow conversion under test.
std::string bytes(const fs::path& p)
{
	const std::u8string s = p.u8string();
	return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

/// A fresh folder named in Cyrillic ("огонь", fire), with escapes so the
/// compiler's idea of the source's encoding does not matter.
fs::path cyrillicDir()
{
	const fs::path dir = fs::temp_directory_path() / "fxforge_tests" / fs::path(u8"огонь");
	fs::remove_all(dir);
	fs::create_directories(dir);
	return dir;
}

} // namespace

TEST_CASE("a narrow path string is read as UTF-8")
{
	const fs::path dir = cyrillicDir();
	CHECK(fs::path(bytes(dir)) == dir);
	CHECK(bytes(fs::path(bytes(dir))) == bytes(dir));
	CHECK(fileExists(bytes(dir / "missing.fxeffect")) == false);
}

TEST_CASE("an effect, its model and its bake cache load from a folder named in Cyrillic")
{
	const fs::path dir = cyrillicDir();
	const fs::path samples = fs::path(FXFORGE_SAMPLES_DIR);
	fs::copy_file(samples / "models" / "orb.glb", dir / "orb.glb");
	fs::copy_file(samples / "effects" / "fire_fountain_flames.fxbake", dir / "flames.fxbake");

	Effect effect;
	std::string error;
	REQUIRE_MESSAGE(loadEffect((samples / "effects" / "fireball.fxeffect").string(), effect, error), error);
	const std::string file = bytes(dir / "fireball.fxeffect");
	REQUIRE_MESSAGE(saveEffect(file, effect, error), error);
	// the file is where the UTF-8 name says, not under a garbled one
	CHECK(fs::is_regular_file(dir / "fireball.fxeffect"));
	CHECK(fileExists(file));
	Effect back;
	CHECK_MESSAGE(loadEffect(file, back, error), error);
	CHECK(back.tracks.size() == effect.tracks.size());

	AssetCache assets;
	assets.setBaseDir(bytes(dir));
	CHECK_MESSAGE(assets.model("orb.glb", &error) != nullptr, error);
	CHECK_MESSAGE(assets.bake("flames.fxbake", &error) != nullptr, error);
	fs::remove_all(dir);
}
