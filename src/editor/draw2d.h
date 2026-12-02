#pragma once

// A small 2D painter over gamegui's Renderer for the editor's custom views:
// filled rectangles, lines, diamonds and text, clipped to a rectangle.
// Coordinates are window units, as gamegui lays out its windows.

#include <glm/glm.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace gui {
class Renderer;
class Image;
class Font;
}

namespace fx {

struct Box {
	float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	float w() const { return x1 - x0; }
	float h() const { return y1 - y0; }
	bool contains(glm::vec2 p) const { return p.x >= x0 && p.x < x1 && p.y >= y0 && p.y < y1; }
	Box inset(float d) const { return { x0 + d, y0 + d, x1 - d, y1 - d }; }
	Box intersect(const Box& o) const
	{
		return { std::max(x0, o.x0), std::max(y0, o.y0), std::min(x1, o.x1), std::min(y1, o.y1) };
	}
};

enum class Align { Left, Center, Right };

class Painter {
public:
	void begin(gui::Renderer& r, const gui::Image* white, gui::Font* font, gui::Font* small, const Box& clip);

	void rect(const Box& b, const glm::vec4& color);
	void frame(const Box& b, const glm::vec4& color, float width = 1.f);
	void line(glm::vec2 a, glm::vec2 b, const glm::vec4& color, float width = 1.f);
	void polyline(const std::vector<glm::vec2>& pts, const glm::vec4& color, float width = 1.f);
	/// A square turned 45 degrees, `r` from the centre to a corner.
	void diamond(glm::vec2 c, float r, const glm::vec4& color);
	/// A filled triangle.
	void triangle(glm::vec2 a, glm::vec2 b, glm::vec2 c, const glm::vec4& color);
	/// Text in `b`, centred vertically. Small uses the small font.
	void text(const Box& b, const std::string& s, const glm::vec4& color, Align align = Align::Left, bool small = false);
	float textWidth(const std::string& s, bool small = false) const;

	void pushClip(const Box& b);
	void popClip();
	const Box& clip() const { return m_clip.back(); }

private:
	gui::Renderer* m_r = nullptr;
	const gui::Image* m_white = nullptr;
	gui::Font* m_font = nullptr;
	gui::Font* m_small = nullptr;
	std::vector<Box> m_clip;
};

/// Editor colours.
namespace theme {
	inline const glm::vec4 bg{ 0.105f, 0.11f, 0.125f, 1.f };
	inline const glm::vec4 panel{ 0.135f, 0.14f, 0.16f, 1.f };
	inline const glm::vec4 panelAlt{ 0.155f, 0.16f, 0.18f, 1.f };
	inline const glm::vec4 header{ 0.18f, 0.19f, 0.215f, 1.f };
	inline const glm::vec4 border{ 0.06f, 0.065f, 0.075f, 1.f };
	inline const glm::vec4 text{ 0.86f, 0.87f, 0.9f, 1.f };
	inline const glm::vec4 dim{ 0.55f, 0.57f, 0.62f, 1.f };
	inline const glm::vec4 accent{ 0.98f, 0.62f, 0.2f, 1.f };
	inline const glm::vec4 select{ 0.25f, 0.42f, 0.7f, 1.f };
	inline const glm::vec4 field{ 0.09f, 0.095f, 0.105f, 1.f };
	inline const glm::vec4 playhead{ 0.95f, 0.3f, 0.3f, 1.f };
	inline const glm::vec4 key{ 0.95f, 0.85f, 0.35f, 1.f };
	inline glm::vec4 withAlpha(glm::vec4 c, float a) { c.a = a; return c; }
}

/// A colour per track type, for chips and clip bars.
glm::vec4 trackColor(int trackType);

} // namespace fx
