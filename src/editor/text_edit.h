#pragma once

// One line of text being typed into a field: the text, the caret and the
// selection, with the moves a keyboard and a mouse make on them. No drawing
// and no input library here, so the unit tests cover it.

#include <cstddef>
#include <string>
#include <vector>

namespace fx {

class TextEdit {
public:
	/// The most a field holds: a one-line field needs far less, and drawing
	/// measures the text at every caret stop.
	static constexpr size_t kMaxBytes = 1024;

	/// How far a move or an erase reaches.
	enum class Span { Char, Word, Line };

	/// Starts on `text` with all of it selected, so typing replaces it.
	void set(std::string text);

	const std::string& text() const { return m_text; }
	/// Byte offsets into text(), always between two characters.
	size_t caret() const { return m_caret; }
	size_t selBegin() const { return m_caret < m_anchor ? m_caret : m_anchor; }
	size_t selEnd() const { return m_caret < m_anchor ? m_anchor : m_caret; }
	bool hasSelection() const { return m_caret != m_anchor; }
	std::string selected() const { return m_text.substr(selBegin(), selEnd() - selBegin()); }

	/// Typed or pasted text takes the selection's place. Line breaks and
	/// other control characters are left out: a field is one line.
	void insert(const std::string& utf8);
	void insert(unsigned codepoint);
	/// Erases the selection; with none, `span` before the caret or after it.
	void erase(bool forward, Span span);

	/// `extend` keeps the selection's other end where it is (Shift held).
	void move(bool forward, Span span, bool extend);
	/// The caret goes to the character boundary nearest `byte`.
	void moveTo(size_t byte, bool extend);
	void selectAll();

	/// Every place the caret can stand, first to last.
	std::vector<size_t> stops() const;

private:
	size_t step(size_t from, bool forward, Span span) const;

	std::string m_text;
	size_t m_caret = 0;
	size_t m_anchor = 0;	///< the selection's other end
};

} // namespace fx
