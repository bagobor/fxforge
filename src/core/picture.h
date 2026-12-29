#pragma once
// Pictures compared: two renders of an effect, or a render and the picture
// it should look like. The numbers say how far apart they are, and where;
// the difference picture shows it.

#include <cstdint>
#include <string>
#include <vector>

namespace fx {

/// RGBA8 rows, top first.
struct Picture {
	std::vector<uint8_t> rgba;
	uint32_t width = 0, height = 0;

	bool valid() const { return width > 0 && height > 0 && rgba.size() >= size_t(width) * height * 4; }
};

/// Reads a PNG or JPEG (what stb_image reads). Transparent parts count as
/// black: the alpha is multiplied in.
bool loadPicture(const std::string& path, Picture& out, std::string& error);

/// The picture at another size; each new pixel is the mean of the area it
/// covers.
Picture resized(const Picture& from, uint32_t width, uint32_t height);

struct PictureDifference {
	float changed = 0.f;		///< share of the pixels that differ by more than 8 of 255 in a channel, 0..1
	float mean = 0.f;			///< mean difference of a channel, 0..255
	float rms = 0.f;			///< the same, large differences counting more
	/// `rms` with both pictures blurred first: what is left when sparks land
	/// elsewhere but the light and the shapes agree.
	float blurredRms = 0.f;
	int boxX = 0, boxY = 0, boxW = 0, boxH = 0;	///< around the changed pixels; empty for none
	float meanA[3] = {}, meanB[3] = {};			///< each picture's mean colour, 0..255
};

/// Two pictures of one size.
PictureDifference compare(const Picture& a, const Picture& b);

/// How far each pixel differs, times `gain`, in greys on black.
Picture differencePicture(const Picture& a, const Picture& b, float gain = 4.f);

} // namespace fx
