#pragma once

// Pictures and video out of rendered frames: PNG files, contact sheets (a
// grid of frames with their times, so a whole effect reads at one glance)
// and video files.
//
// A video's format follows its name:
//
//   out.mov           Motion-JPEG with 16-bit PCM sound, written here with
//                     no other program; plays in QuickTime, VLC and ffmpeg
//   out.mp4 / .webm / .mkv / .gif
//                     the same .mov, converted by `ffmpeg` (which must be on
//                     the PATH) when the video is closed
//   frames/ or f_%04d.png
//                     numbered PNG files, one per frame, no sound

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace fx {

/// The longest side of a picture this writes: 16384 x 16384 x 4 bytes still
/// fits the int the PNG writer counts in.
inline constexpr uint32_t kMaxPictureSide = 16384;

/// RGBA8 rows, top first. Makes the folder the file goes in if need be.
bool writePng(const std::string& path, const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height);
/// A PNG file in memory (for MCP image results).
std::vector<uint8_t> encodePng(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height);

struct VideoOptions {
	int fps = 30;
	int quality = 92;			///< JPEG quality, 1..100
	uint32_t audioRate = 0;		///< sample rate of the stereo sound; 0 = no sound
};

class VideoWriter {
public:
	VideoWriter();
	~VideoWriter();
	VideoWriter(const VideoWriter&) = delete;
	VideoWriter& operator=(const VideoWriter&) = delete;

	/// Which kind of output a name asks for: "mov", "ffmpeg", "png" or ""
	/// (unknown).
	static std::string kindOf(const std::string& path);

	bool open(const std::string& path, uint32_t width, uint32_t height, const VideoOptions& options, std::string& error);
	/// RGBA8 rows, top first, of the size given to open().
	bool addFrame(const std::vector<uint8_t>& rgba);
	/// Interleaved stereo samples for the frames added so far. Ignored by
	/// outputs without sound.
	void addAudio(const float* stereo, size_t frames);
	/// Finishes the file (and runs ffmpeg for the formats that need it).
	bool close(std::string& error);
	/// Gives the video up: the file being written is removed (PNG frames
	/// already written stay). What the destructor does to a video left open.
	void cancel();

	bool isOpen() const;
	size_t frames() const;
	/// Whether the output keeps sound.
	bool takesAudio() const;
	const std::string& kind() const;

private:
	struct Impl;
	std::unique_ptr<Impl> m;
};

struct SheetFrame {
	std::vector<uint8_t> rgba;
	uint32_t width = 0, height = 0;
	std::string label;	///< drawn in the corner, cut to the frame's width; see drawLabel
};

/// Tiles frames of one size, row by row, `columns` to a row (0 = a square-ish
/// grid), with a thin gap and each frame's label.
bool composeSheet(const std::vector<SheetFrame>& frames, int columns, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height);

/// Draws a label on a dark plate with its top left corner at x, y. It has
/// letters, digits and ".:-_+=/%,#()[]"; anything else leaves a gap.
void drawLabel(std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, int x, int y, const std::string& text, int scale = 2);

} // namespace fx
