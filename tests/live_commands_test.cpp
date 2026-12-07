// A live session's requests, and the document edits under them. No GPU.

#include <doctest/doctest.h>

#include "editor/editor_state.h"

using namespace fx;

namespace {

Document oneTrack()
{
	Effect e;
	e.addTrack(TrackType::Particles, "a");
	Document d;
	d.reset(std::move(e), "");
	return d;
}

} // namespace

TEST_CASE("apply is one undo step and one revision")
{
	Document d = oneTrack();
	const uint64_t r = d.revision();
	std::string error;
	REQUIRE(d.apply("two edits", [](Effect& e, std::string&) { e.tracks[0].start = 0.5f; e.name = "x"; return true; }, error));
	CHECK(d.revision() == r + 1);
	CHECK(d.undoLabel() == "two edits");
	REQUIRE(d.undo());
	CHECK(d.revision() == r + 2);
	CHECK(d.redoLabel() == "two edits");
	CHECK(d.effect.tracks[0].start == 0.f);
	CHECK(d.effect.name == "Untitled");
	CHECK_FALSE(d.canUndo());
}

TEST_CASE("a failed apply leaves nothing behind")
{
	Document d = oneTrack();
	const uint64_t r = d.revision();
	std::string error;
	CHECK_FALSE(d.apply("half", [](Effect& e, std::string& why) { e.name = "x"; why = "no"; return false; }, error));
	CHECK(error == "no");
	CHECK(d.effect.name == "Untitled");
	CHECK(d.revision() == r);
	CHECK_FALSE(d.canUndo());
}

TEST_CASE("an apply that changes nothing adds no step")
{
	Document d = oneTrack();
	const uint64_t r = d.revision();
	std::string error;
	REQUIRE(d.apply("nothing", [](Effect&, std::string&) { return true; }, error));
	CHECK(d.revision() == r);
	CHECK_FALSE(d.canUndo());
}

TEST_CASE("a hand edit not yet committed keeps its own step")
{
	Document d = oneTrack();
	std::string error;
	d.effect.name = "by hand";
	REQUIRE(d.apply("mcp", [](Effect& e, std::string&) { e.tracks[0].start = 0.5f; return true; }, error));
	REQUIRE(d.undo());
	CHECK(d.effect.name == "by hand");
	CHECK(d.effect.tracks[0].start == 0.f);
}

TEST_CASE("several tracks can be selected, the first of them for editing")
{
	Effect e;
	const uint32_t a = e.addTrack(TrackType::Particles, "a").id;
	const uint32_t b = e.addTrack(TrackType::Particles, "b").id;
	const uint32_t c = e.addTrack(TrackType::Particles, "c").id;
	Document d;
	d.reset(std::move(e), "");
	d.selectTracks({ b, c, b });
	CHECK(d.selected() == std::vector<uint32_t>{ b, c });
	d.toggleMark(a);
	CHECK(d.selected() == std::vector<uint32_t>{ b, c, a });
	d.toggleMark(b);
	CHECK(d.selected() == std::vector<uint32_t>{ c, a });
	d.effect.remove(a);
	d.refresh();
	CHECK(d.selected() == std::vector<uint32_t>{ c });
	d.select(b);
	CHECK(d.selected() == std::vector<uint32_t>{ b });
	d.selectTracks({});
	CHECK(d.selected().empty());
}
