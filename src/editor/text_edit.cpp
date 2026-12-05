#include "editor/text_edit.h"

#include <algorithm>
#include <cstring>

namespace fx {

namespace {

bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

/// What a word jump stops at. A number with its sign and point is one word,
/// and so is each part of a file's path.
bool separator(char c) { return c == ' ' || c == '\t' || std::strchr("/\\,;:()[]{}<>\"'|", c) != nullptr; }

void appendUtf8(std::string& s, unsigned cp)
{
	if (cp < 0x80) s += char(cp);
	else if (cp < 0x800) { s += char(0xC0 | (cp >> 6)); s += char(0x80 | (cp & 0x3F)); }
	else if (cp < 0x10000) { s += char(0xE0 | (cp >> 12)); s += char(0x80 | ((cp >> 6) & 0x3F)); s += char(0x80 | (cp & 0x3F)); }
	else { s += char(0xF0 | (cp >> 18)); s += char(0x80 | ((cp >> 12) & 0x3F)); s += char(0x80 | ((cp >> 6) & 0x3F)); s += char(0x80 | (cp & 0x3F)); }
}

} // namespace

void TextEdit::set(std::string text)
{
	m_text = std::move(text);
	selectAll();
}

void TextEdit::selectAll()
{
	m_anchor = 0;
	m_caret = m_text.size();
}

size_t TextEdit::step(size_t from, bool forward, Span span) const
{
	if (span == Span::Line)
		return forward ? m_text.size() : 0;
	auto one = [this, forward](size_t at) {
		if (forward) {
			if (at < m_text.size()) ++at;
			while (at < m_text.size() && continuation(m_text[at])) ++at;
		} else {
			if (at > 0) --at;
			while (at > 0 && continuation(m_text[at])) --at;
		}
		return at;
	};
	if (span == Span::Char)
		return one(from);
	// a word: over the separators next to the caret, then to the word's end
	size_t at = from;
	if (forward) {
		while (at < m_text.size() && separator(m_text[at])) at = one(at);
		while (at < m_text.size() && !separator(m_text[at])) at = one(at);
	} else {
		while (at > 0 && separator(m_text[one(at)])) at = one(at);
		while (at > 0 && !separator(m_text[one(at)])) at = one(at);
	}
	return at;
}

void TextEdit::insert(const std::string& utf8)
{
	std::string clean;
	clean.reserve(utf8.size());
	for (const char c : utf8)
		if (static_cast<unsigned char>(c) >= 32 && c != 127) clean += c;
	const size_t from = selBegin();
	const size_t room = kMaxBytes - std::min(kMaxBytes, m_text.size() - (selEnd() - from));
	if (clean.size() > room) {
		// cut at a character's start
		size_t cut = room;
		while (cut > 0 && continuation(clean[cut])) --cut;
		clean.resize(cut);
	}
	m_text.replace(from, selEnd() - from, clean);
	m_caret = m_anchor = from + clean.size();
}

void TextEdit::insert(unsigned codepoint)
{
	if (codepoint < 32 || codepoint == 127)
		return;
	std::string s;
	appendUtf8(s, codepoint);
	insert(s);
}

void TextEdit::erase(bool forward, Span span)
{
	if (!hasSelection())
		m_anchor = step(m_caret, forward, span);
	const size_t from = selBegin();
	m_text.erase(from, selEnd() - from);
	m_caret = m_anchor = from;
}

void TextEdit::move(bool forward, Span span, bool extend)
{
	if (hasSelection() && !extend && span == Span::Char) {
		// an arrow alone drops the selection and stays at its end
		m_caret = m_anchor = forward ? selEnd() : selBegin();
		return;
	}
	m_caret = step(m_caret, forward, span);
	if (!extend) m_anchor = m_caret;
}

void TextEdit::moveTo(size_t byte, bool extend)
{
	if (byte > m_text.size()) byte = m_text.size();
	while (byte > 0 && byte < m_text.size() && continuation(m_text[byte])) --byte;
	m_caret = byte;
	if (!extend) m_anchor = m_caret;
}

std::vector<size_t> TextEdit::stops() const
{
	std::vector<size_t> out{ 0 };
	for (size_t at = 0; at < m_text.size();) {
		at = step(at, true, Span::Char);
		out.push_back(at);
	}
	return out;
}

} // namespace fx
