#pragma once

// A small 2D painter over gamegui's Renderer for the editor's custom views:
// filled rectangles, lines and text, clipped to a rectangle, and rounded
// boxes, circles and diamonds drawn from distance fields, which stay sharp
// and antialiased at any size and pixel density.
// Coordinates are window units, as gamegui lays out its windows.

#include <glm/glm.hpp>

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace gui {
class Renderer;
class Image;
class Imageset;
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

/// The icons in data/imageset/shapes_field.png, in its order (see
/// tools/draw_shape_masks.py). The first ones are ToolbarView::Icon's.
enum class ShapeIcon {
	New, Open, Save, Undo, Redo, Play, Pause, Stop, Next, Add, Duplicate, Delete, Bake, Unbake, Export,
	Move, Rotate, Scale, World, Local, Snap, Zoom, Pan,
	Count
};

/// The distance field shapes the painter draws: images over the cells of
/// data/imageset/shapes_field.png (see tools/draw_shape_masks.py), white, so
/// that the painter's colour is theirs. Rounded boxes are the circle sliced
/// by their corner radius, made the first time a radius is asked for.
class ShapeImages {
public:
	/// `fieldTexture`: the atlas's ordinal in `set`, `atlasWidth` its width in
	/// texels. Icons whose cell lies past that width stay undefined.
	ShapeImages(gui::Imageset& set, size_t fieldTexture, float atlasWidth);

	const gui::Image* circle() const { return m_circle; }
	const gui::Image* diamond() const { return m_diamond; }
	/// An icon on a 16 x 16 unit grid; null when the atlas has no cell for it.
	const gui::Image* icon(ShapeIcon i) const { return m_icons[size_t(i)]; }
	/// A box with corners of `radius` window units (rounded to a quarter).
	const gui::Image* rounded(float radius);

private:
	const gui::Image* define(const std::string& name, float cellX, float size, float slice);

	gui::Imageset& m_set;
	size_t m_texture;
	const gui::Image* m_circle = nullptr;
	const gui::Image* m_diamond = nullptr;
	const gui::Image* m_icons[size_t(ShapeIcon::Count)] = {};
	std::map<int, const gui::Image*> m_rounded;	///< by radius in quarter units
};

class Painter {
public:
	void begin(gui::Renderer& r, const gui::Image* white, ShapeImages* shapes, gui::Font* font, gui::Font* small,
		const Box& clip);

	void rect(const Box& b, const glm::vec4& color);
	/// A box with round corners of `radius` (a pill where it is lower than 2 radius).
	void roundRect(const Box& b, const glm::vec4& color, float radius);
	/// The same with a border `borderWidth` wide inside its edge. The border is
	/// the whole shape under the fill, so the fill should be opaque: a
	/// translucent one shows the border colour through it.
	void roundRect(const Box& b, const glm::vec4& fill, float radius, const glm::vec4& border, float borderWidth = 1.f);
	void circle(glm::vec2 c, float r, const glm::vec4& color);
	void circle(glm::vec2 c, float r, const glm::vec4& fill, const glm::vec4& border, float borderWidth = 1.f);
	void frame(const Box& b, const glm::vec4& color, float width = 1.f);
	void line(glm::vec2 a, glm::vec2 b, const glm::vec4& color, float width = 1.f);
	void polyline(const std::vector<glm::vec2>& pts, const glm::vec4& color, float width = 1.f);
	/// A square turned 45 degrees, `r` from the centre to a corner.
	void diamond(glm::vec2 c, float r, const glm::vec4& color);
	/// An icon filling `b` (16 units square at its own size). False when the
	/// shapes are not loaded: the caller draws it some other way.
	bool icon(ShapeIcon i, const Box& b, const glm::vec4& color);
	/// A filled triangle.
	void triangle(glm::vec2 a, glm::vec2 b, glm::vec2 c, const glm::vec4& color);
	/// Text in `b`, centred vertically. Small uses the small font. `shadow`
	/// puts a soft drop shadow under it, from the font's distance field, for
	/// text over the 3D view.
	void text(const Box& b, const std::string& s, const glm::vec4& color, Align align = Align::Left, bool small = false,
		bool shadow = false);
	float textWidth(const std::string& s, bool small = false) const;

	void pushClip(const Box& b);
	void popClip();
	const Box& clip() const { return m_clip.back(); }

private:
	void field(const gui::Image* img, const Box& b, const glm::vec4& color);

	gui::Renderer* m_r = nullptr;
	const gui::Image* m_white = nullptr;
	ShapeImages* m_shapes = nullptr;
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
	/// Corner radius of fields, buttons and clip bars.
	inline constexpr float radius = 3.f;
	inline glm::vec4 withAlpha(glm::vec4 c, float a) { c.a = a; return c; }
}

/// A colour per track type, for chips and clip bars.
glm::vec4 trackColor(int trackType);

} // namespace fx
