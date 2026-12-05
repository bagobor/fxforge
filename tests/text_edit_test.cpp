#include <doctest/doctest.h>

#include "editor/text_edit.h"

using fx::TextEdit;
using Span = fx::TextEdit::Span;

TEST_CASE("a field's text starts selected, so typing replaces it")
{
	TextEdit e;
	e.set("12.5");
	CHECK(e.selected() == "12.5");
	e.insert('3');
	e.insert('7');
	CHECK(e.text() == "37");
	CHECK(e.caret() == 2);
	CHECK_FALSE(e.hasSelection());
}

TEST_CASE("Shift with a word jump selects the value and Delete removes it")
{
	TextEdit e;
	e.set("-12.5");
	e.move(true, Span::Char, false);	// drops the selection, caret at the end
	CHECK(e.caret() == 5);
	e.move(false, Span::Word, true);
	CHECK(e.selected() == "-12.5");	// a number is one word
	e.erase(true, Span::Char);
	CHECK(e.text().empty());
}

TEST_CASE("word jumps stop at the parts of a path")
{
	TextEdit e;
	e.set("../models/orb.glb");
	e.move(true, Span::Line, false);
	e.move(false, Span::Word, false);
	CHECK(e.caret() == 10);
	e.move(false, Span::Word, false);
	CHECK(e.caret() == 3);
	e.move(true, Span::Word, true);
	CHECK(e.selected() == "models");
	e.insert("meshes");
	CHECK(e.text() == "../meshes/orb.glb");
}

TEST_CASE("erasing takes a character, a word or the line's rest")
{
	TextEdit e;
	e.set("fire fountain");
	e.move(true, Span::Line, false);
	e.erase(false, Span::Char);
	CHECK(e.text() == "fire fountai");
	e.erase(false, Span::Word);
	CHECK(e.text() == "fire ");
	e.move(false, Span::Line, false);
	e.erase(true, Span::Char);
	CHECK(e.text() == "ire ");
	e.erase(true, Span::Line);
	CHECK(e.text().empty());
	e.erase(false, Span::Char);	// nothing left: no harm
	CHECK(e.text().empty());
}

TEST_CASE("the caret never lands inside a character")
{
	TextEdit e;
	e.set("о\xD0\xB3онь");	// Cyrillic, two bytes a letter
	CHECK(e.stops().size() == 6);
	e.moveTo(3, false);
	CHECK(e.caret() == 2);
	e.move(true, Span::Char, true);
	CHECK(e.selected() == "\xD0\xB3");
	e.erase(false, Span::Char);
	CHECK(e.text() == "оонь");
	e.insert(0x44F);	// я
	CHECK(e.text() == "о\xD1\x8Fонь");
}

TEST_CASE("a pasted line break does not reach the field")
{
	TextEdit e;
	e.set("");
	e.insert("spark\n\tshower\r\n");
	CHECK(e.text() == "sparkshower");
}

TEST_CASE("a field takes at most kMaxBytes, cut between characters")
{
	TextEdit e;
	e.set("");
	std::string long_text;
	for (size_t i = 0; i < TextEdit::kMaxBytes; ++i) long_text += "\xD0\xB0";	// a, two bytes each
	e.insert(long_text);
	CHECK(e.text().size() == TextEdit::kMaxBytes);
	e.insert('x');
	CHECK(e.text().size() == TextEdit::kMaxBytes);
	e.selectAll();
	e.insert("ok");
	CHECK(e.text() == "ok");
}

TEST_CASE("an arrow alone drops the selection at its end")
{
	TextEdit e;
	e.set("abcdef");
	e.moveTo(1, false);
	e.moveTo(4, true);
	CHECK(e.selected() == "bcd");
	e.move(false, Span::Char, false);
	CHECK(e.caret() == 1);
	CHECK_FALSE(e.hasSelection());
	e.selectAll();
	e.move(true, Span::Char, false);
	CHECK(e.caret() == 6);
}
