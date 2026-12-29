#include "core/video.h"

#include "core/process.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace fs = std::filesystem;

namespace fx {

namespace {

void appendBytes(void* context, void* data, int size)
{
	auto* out = static_cast<std::vector<uint8_t>*>(context);
	const auto* p = static_cast<const uint8_t*>(data);
	out->insert(out->end(), p, p + size);
}

std::string lowerExtension(const std::string& path)
{
	std::string ext = fs::path(path).extension().string();
	std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
	return ext;
}

/// Big-endian bytes of a QuickTime atom tree.
struct Atoms {
	std::vector<uint8_t> d;

	void u8(uint32_t v) { d.push_back(uint8_t(v)); }
	void u16(uint32_t v) { u8(v >> 8); u8(v); }
	void u32(uint32_t v) { u16(v >> 16); u16(v); }
	void u64(uint64_t v) { u32(uint32_t(v >> 32)); u32(uint32_t(v)); }
	void tag(const char* fourcc) { d.insert(d.end(), fourcc, fourcc + 4); }
	void zeros(size_t n) { d.insert(d.end(), n, 0); }
	size_t begin(const char* type)
	{
		const size_t at = d.size();
		u32(0);
		tag(type);
		return at;
	}
	void end(size_t at)
	{
		const uint32_t size = uint32_t(d.size() - at);
		d[at] = uint8_t(size >> 24);
		d[at + 1] = uint8_t(size >> 16);
		d[at + 2] = uint8_t(size >> 8);
		d[at + 3] = uint8_t(size);
	}
	void matrix()
	{
		const uint32_t m[9] = { 0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000 };
		for (uint32_t v : m) u32(v);
	}
};

struct Chunk {
	uint64_t offset = 0;
	uint32_t samples = 0;
	uint32_t bytes = 0;
};

void handler(Atoms& a, const char* type, const char* subtype)
{
	const size_t at = a.begin("hdlr");
	a.u32(0);
	a.tag(type);
	a.tag(subtype);
	a.zeros(12);	// manufacturer, flags, flags mask
	a.u8(0);		// an empty name
	a.end(at);
}

void dataInfo(Atoms& a)
{
	handler(a, "dhlr", "alis");
	const size_t dinf = a.begin("dinf");
	const size_t dref = a.begin("dref");
	a.u32(0);
	a.u32(1);
	a.u32(12);
	a.tag("alis");
	a.u32(1);	// the media is in this file
	a.end(dref);
	a.end(dinf);
}

/// stts, stsc, stsz and co64 of a track whose samples all last `delta`.
void sampleTables(Atoms& a, const std::vector<Chunk>& chunks, uint32_t delta, uint32_t uniformSize)
{
	uint64_t total = 0;
	for (const Chunk& c : chunks) total += c.samples;

	size_t at = a.begin("stts");
	a.u32(0);
	a.u32(1);
	a.u32(uint32_t(total));
	a.u32(delta);
	a.end(at);

	// one stsc entry per run of chunks holding the same number of samples
	at = a.begin("stsc");
	a.u32(0);
	const size_t countAt = a.d.size();
	a.u32(0);
	uint32_t runs = 0, last = 0;
	for (size_t i = 0; i < chunks.size(); ++i) {
		if (i && chunks[i].samples == last)
			continue;
		a.u32(uint32_t(i + 1));
		a.u32(chunks[i].samples);
		a.u32(1);
		last = chunks[i].samples;
		++runs;
	}
	a.d[countAt] = uint8_t(runs >> 24);
	a.d[countAt + 1] = uint8_t(runs >> 16);
	a.d[countAt + 2] = uint8_t(runs >> 8);
	a.d[countAt + 3] = uint8_t(runs);
	a.end(at);

	at = a.begin("stsz");
	a.u32(0);
	a.u32(uniformSize);
	a.u32(uint32_t(total));
	if (uniformSize == 0)
		for (const Chunk& c : chunks) a.u32(c.bytes);	// one sample per chunk
	a.end(at);

	at = a.begin("co64");
	a.u32(0);
	a.u32(uint32_t(chunks.size()));
	for (const Chunk& c : chunks) a.u64(c.offset);
	a.end(at);
}

// 5x7 glyphs, one row per byte, the left pixel in bit 4.
struct Glyph {
	char c;
	uint8_t rows[7];
};
constexpr Glyph kGlyphs[] = {
	{ '0', { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E } }, { '1', { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E } },
	{ '2', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F } }, { '3', { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E } },
	{ '4', { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 } }, { '5', { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E } },
	{ '6', { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E } }, { '7', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 } },
	{ '8', { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E } }, { '9', { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C } },
	{ '.', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C } }, { 's', { 0x00, 0x00, 0x0F, 0x10, 0x0E, 0x01, 0x1E } },
	{ '-', { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 } }, { ':', { 0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00 } },
	{ 'x', { 0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11 } },
	{ 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } }, { 'B', { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E } },
	{ 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E } }, { 'D', { 0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E } },
	{ 'E', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F } }, { 'F', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 } },
	{ 'G', { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F } }, { 'H', { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
	{ 'I', { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } }, { 'J', { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C } },
	{ 'K', { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 } }, { 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F } },
	{ 'M', { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 } }, { 'N', { 0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11 } },
	{ 'O', { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } }, { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } },
	{ 'Q', { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D } }, { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
	{ 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } }, { 'T', { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
	{ 'U', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } }, { 'V', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 } },
	{ 'W', { 0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A } }, { 'X', { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 } },
	{ 'Y', { 0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04 } }, { 'Z', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F } },
	{ 'a', { 0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F } }, { 'b', { 0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x1E } },
	{ 'c', { 0x00, 0x00, 0x0E, 0x10, 0x10, 0x11, 0x0E } }, { 'd', { 0x01, 0x01, 0x0D, 0x13, 0x11, 0x11, 0x0F } },
	{ 'e', { 0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E } }, { 'f', { 0x06, 0x09, 0x08, 0x1C, 0x08, 0x08, 0x08 } },
	{ 'g', { 0x00, 0x0F, 0x11, 0x11, 0x0F, 0x01, 0x0E } }, { 'h', { 0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x11 } },
	{ 'i', { 0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E } }, { 'j', { 0x02, 0x00, 0x06, 0x02, 0x02, 0x12, 0x0C } },
	{ 'k', { 0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12 } }, { 'l', { 0x0C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } },
	{ 'm', { 0x00, 0x00, 0x1A, 0x15, 0x15, 0x11, 0x11 } }, { 'n', { 0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11 } },
	{ 'o', { 0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E } }, { 'p', { 0x00, 0x00, 0x1E, 0x11, 0x1E, 0x10, 0x10 } },
	{ 'q', { 0x00, 0x00, 0x0D, 0x13, 0x0F, 0x01, 0x01 } }, { 'r', { 0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10 } },
	{ 't', { 0x08, 0x08, 0x1C, 0x08, 0x08, 0x09, 0x06 } }, { 'u', { 0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0D } },
	{ 'v', { 0x00, 0x00, 0x11, 0x11, 0x11, 0x0A, 0x04 } }, { 'w', { 0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0A } },
	{ 'y', { 0x00, 0x00, 0x11, 0x11, 0x0F, 0x01, 0x0E } }, { 'z', { 0x00, 0x00, 0x1F, 0x02, 0x04, 0x08, 0x1F } },
	{ '_', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F } }, { '+', { 0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00 } },
	{ '=', { 0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00 } }, { '/', { 0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x00 } },
	{ '%', { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 } }, { '(', { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 } },
	{ ')', { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 } }, { ',', { 0x00, 0x00, 0x00, 0x00, 0x0C, 0x04, 0x08 } },
	{ '#', { 0x0A, 0x0A, 0x1F, 0x0A, 0x1F, 0x0A, 0x0A } }, { '[', { 0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E } },
	{ ']', { 0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E } },
};

} // namespace

bool writePng(const std::string& path, const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height)
{
	if (width == 0 || height == 0 || width > kMaxPictureSide || height > kMaxPictureSide || rgba.size() < size_t(width) * height * 4)
		return false;
	std::error_code ec;
	if (const fs::path folder = fs::path(path).parent_path(); !folder.empty())
		fs::create_directories(folder, ec);
	return stbi_write_png(path.c_str(), int(width), int(height), 4, rgba.data(), int(width * 4)) != 0;
}

std::vector<uint8_t> encodePng(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height)
{
	std::vector<uint8_t> out;
	if (width == 0 || height == 0 || width > kMaxPictureSide || height > kMaxPictureSide || rgba.size() < size_t(width) * height * 4)
		return out;
	stbi_write_png_to_func(appendBytes, &out, int(width), int(height), 4, rgba.data(), int(width * 4));
	return out;
}

// ---------------------------------------------------------------------------
// VideoWriter
// ---------------------------------------------------------------------------

struct VideoWriter::Impl {
	std::string kind;
	std::string path;		///< what the caller asked for
	std::string movPath;	///< the .mov being written (a temporary for ffmpeg outputs)
	std::string pattern;	///< PNG frames: as asked for, for messages
	std::string framePrefix, frameSuffix;	///< PNG frames: around the number
	int frameDigits = 0;
	uint32_t width = 0, height = 0;
	VideoOptions options;
	FILE* file = nullptr;
	uint64_t pos = 0;
	uint64_t mdatAt = 0;
	bool failed = false;
	size_t frames = 0;
	std::vector<Chunk> video, audio;
	uint64_t audioFrames = 0;
	std::vector<uint8_t> jpeg;
	std::vector<int16_t> pcm;

	bool write(const void* data, size_t bytes)
	{
		if (!file || std::fwrite(data, 1, bytes, file) != bytes) {
			failed = true;
			return false;
		}
		pos += bytes;
		return true;
	}

	std::string frameName(size_t index) const
	{
		std::string number = std::to_string(index);
		if (int(number.size()) < frameDigits)
			number.insert(0, size_t(frameDigits) - number.size(), '0');
		return framePrefix + number + frameSuffix;
	}

	bool finishMov(std::string& error);
};

VideoWriter::VideoWriter() : m(std::make_unique<Impl>()) {}

// A video nobody closed was given up on (an error on the way, say): it is
// not passed off as a finished one.
VideoWriter::~VideoWriter() { cancel(); }

void VideoWriter::cancel()
{
	if (!isOpen())
		return;
	m->kind.clear();
	if (m->file) {
		std::fclose(m->file);
		m->file = nullptr;
		std::error_code ec;
		fs::remove(m->movPath, ec);
	}
}

std::string VideoWriter::kindOf(const std::string& path)
{
	if (path.empty())
		return {};
	std::error_code ec;
	if (path.back() == '/' || path.back() == '\\' || fs::is_directory(path, ec))
		return "png";
	const std::string ext = lowerExtension(path);
	if (ext == ".png")
		return path.find('%') != std::string::npos ? "png" : "";
	if (ext == ".mov")
		return "mov";
	if (ext == ".mp4" || ext == ".m4v" || ext == ".webm" || ext == ".mkv" || ext == ".gif")
		return "ffmpeg";
	return {};
}

bool VideoWriter::open(const std::string& path, uint32_t width, uint32_t height, const VideoOptions& options, std::string& error)
{
	if (isOpen()) {
		error = "a video is already open";
		return false;
	}
	*m = Impl{};
	m->kind = kindOf(path);
	m->path = path;
	m->width = width;
	m->height = height;
	m->options = options;
	m->options.fps = std::clamp(options.fps, 1, 240);
	m->options.quality = std::clamp(options.quality, 1, 100);
	if (width == 0 || height == 0) {
		error = "a video needs a size";
		m->kind.clear();
		return false;
	}
	std::error_code ec;
	if (m->kind == "png") {
		m->options.audioRate = 0;
		if (lowerExtension(path) == ".png") {
			// The file name (a folder's name may hold any % it likes) has
			// one %d, %Nd or %0Nd and no other conversion.
			const size_t name = path.find_last_of("/\\") == std::string::npos ? 0 : path.find_last_of("/\\") + 1;
			const size_t at = path.find('%', name);
			size_t end = at == std::string::npos ? path.size() : at + 1;
			int digits = 0;
			while (end < path.size() && std::isdigit(static_cast<unsigned char>(path[end])) && digits < 100)
				digits = digits * 10 + (path[end++] - '0');
			if (end >= path.size() || path[end] != 'd' || digits > 20 || path.find('%', end) != std::string::npos) {
				error = "frame names take one %d, as in frame_%04d.png";
				m->kind.clear();
				return false;
			}
			m->pattern = path;
			m->framePrefix = path.substr(0, at);
			m->frameDigits = digits;
			m->frameSuffix = path.substr(end + 1);
			if (fs::path(path).has_parent_path())
				fs::create_directories(fs::path(path).parent_path(), ec);
		} else {
			fs::create_directories(path, ec);
			m->pattern = (fs::path(path) / "frame_%05d.png").string();
			m->framePrefix = (fs::path(path) / "frame_").string();
			m->frameDigits = 5;
			m->frameSuffix = ".png";
		}
		return true;
	}
	if (m->kind == "ffmpeg") {
		if (findProgram("ffmpeg").empty()) {
			error = fs::path(path).extension().string() + " needs ffmpeg on the PATH; .mov and PNG frames need nothing";
			m->kind.clear();
			return false;
		}
		m->movPath = path + ".tmp.mov";
	} else if (m->kind == "mov") {
		m->movPath = path;
	} else {
		error = "unknown video format: use .mov, .mp4, .webm, .mkv, .gif, a folder or frame_%04d.png";
		return false;
	}
	if (const fs::path folder = fs::path(m->movPath).parent_path(); !folder.empty())
		fs::create_directories(folder, ec);
	m->file = std::fopen(m->movPath.c_str(), "wb");
	if (!m->file) {
		error = "could not write " + m->movPath;
		m->kind.clear();
		return false;
	}
	Atoms head;
	size_t at = head.begin("ftyp");
	head.tag("qt  ");
	head.u32(0x200);
	head.tag("qt  ");
	head.end(at);
	// the media: its 64-bit size is filled in when the file is closed
	head.u32(1);
	head.tag("mdat");
	m->mdatAt = head.d.size() - 8;
	head.u64(0);
	if (!m->write(head.d.data(), head.d.size())) {
		// nothing was opened as far as the caller can tell
		std::fclose(m->file);
		m->file = nullptr;
		fs::remove(m->movPath, ec);
		error = "could not write " + m->movPath;
		m->kind.clear();
		return false;
	}
	return true;
}

bool VideoWriter::addFrame(const std::vector<uint8_t>& rgba)
{
	if (!isOpen() || rgba.size() < size_t(m->width) * m->height * 4)
		return false;
	if (m->kind == "png") {
		if (!writePng(m->frameName(m->frames + 1), rgba, m->width, m->height)) {
			m->failed = true;
			return false;
		}
		++m->frames;
		return true;
	}
	m->jpeg.clear();
	if (!stbi_write_jpg_to_func(appendBytes, &m->jpeg, int(m->width), int(m->height), 4, rgba.data(), m->options.quality)) {
		m->failed = true;
		return false;
	}
	m->video.push_back({ m->pos, 1, uint32_t(m->jpeg.size()) });
	if (!m->write(m->jpeg.data(), m->jpeg.size()))
		return false;
	++m->frames;
	return true;
}

void VideoWriter::addAudio(const float* stereo, size_t frames)
{
	if (!takesAudio() || !stereo || frames == 0)
		return;
	m->pcm.resize(frames * 2);
	for (size_t i = 0; i < frames * 2; ++i)
		m->pcm[i] = int16_t(std::lround(std::clamp(stereo[i], -1.f, 1.f) * 32767.f));
	// 'sowt' is little-endian, as is every machine this builds for
	m->audio.push_back({ m->pos, uint32_t(frames), uint32_t(frames * 4) });
	if (m->write(m->pcm.data(), frames * 4))
		m->audioFrames += frames;
}

bool VideoWriter::Impl::finishMov(std::string& error)
{
	const uint32_t fps = uint32_t(options.fps);
	const uint32_t movieScale = fps * 100;
	const uint32_t videoDuration = uint32_t(frames) * 100;
	const uint32_t rate = options.audioRate;
	const bool sound = rate > 0 && audioFrames > 0;
	const uint32_t audioDuration = sound ? uint32_t(audioFrames * movieScale / rate) : 0;

	Atoms a;
	const size_t moov = a.begin("moov");
	size_t at = a.begin("mvhd");
	a.u32(0);
	a.u32(0);
	a.u32(0);
	a.u32(movieScale);
	a.u32(std::max(videoDuration, audioDuration));
	a.u32(0x00010000);	// rate 1
	a.u16(0x0100);		// volume 1
	a.zeros(10);
	a.matrix();
	a.zeros(24);
	a.u32(sound ? 3 : 2);	// next track id
	a.end(at);

	auto trackHeader = [&](uint32_t id, uint32_t duration, bool isSound) {
		const size_t tkhd = a.begin("tkhd");
		a.u32(0x0000000F);	// enabled, in the movie and its preview
		a.u32(0);
		a.u32(0);
		a.u32(id);
		a.u32(0);
		a.u32(duration);
		a.zeros(8);
		a.u16(0);
		a.u16(0);
		a.u16(isSound ? 0x0100 : 0);
		a.u16(0);
		a.matrix();
		a.u32(isSound ? 0 : width << 16);
		a.u32(isSound ? 0 : height << 16);
		a.end(tkhd);
	};
	auto mediaHeader = [&](uint32_t scale, uint32_t duration) {
		const size_t mdhd = a.begin("mdhd");
		a.u32(0);
		a.u32(0);
		a.u32(0);
		a.u32(scale);
		a.u32(duration);
		a.u16(0);
		a.u16(0);
		a.end(mdhd);
	};

	// video
	{
		const size_t trak = a.begin("trak");
		trackHeader(1, videoDuration, false);
		const size_t mdia = a.begin("mdia");
		mediaHeader(movieScale, videoDuration);
		handler(a, "mhlr", "vide");
		const size_t minf = a.begin("minf");
		at = a.begin("vmhd");
		a.u32(1);
		a.u16(0x0040);
		a.u16(0x8000);
		a.u16(0x8000);
		a.u16(0x8000);
		a.end(at);
		dataInfo(a);
		const size_t stbl = a.begin("stbl");
		const size_t stsd = a.begin("stsd");
		a.u32(0);
		a.u32(1);
		const size_t entry = a.begin("jpeg");
		a.zeros(6);
		a.u16(1);			// data reference
		a.u16(0);			// version
		a.u16(0);			// revision
		a.tag("fxfg");		// vendor
		a.u32(0);			// temporal quality
		a.u32(512);			// spatial quality
		a.u16(width);
		a.u16(height);
		a.u32(0x00480000);	// 72 dpi
		a.u32(0x00480000);
		a.u32(0);
		a.u16(1);			// frames per sample
		const char name[] = "Photo - JPEG";
		a.u8(uint32_t(sizeof(name) - 1));
		a.d.insert(a.d.end(), name, name + sizeof(name) - 1);
		a.zeros(31 - (sizeof(name) - 1));
		a.u16(24);			// depth
		a.u16(0xFFFF);		// no colour table
		a.end(entry);
		a.end(stsd);
		sampleTables(a, video, 100, 0);
		a.end(stbl);
		a.end(minf);
		a.end(mdia);
		a.end(trak);
	}
	if (sound) {
		const size_t trak = a.begin("trak");
		trackHeader(2, audioDuration, true);
		const size_t mdia = a.begin("mdia");
		mediaHeader(rate, uint32_t(audioFrames));
		handler(a, "mhlr", "soun");
		const size_t minf = a.begin("minf");
		at = a.begin("smhd");
		a.u32(0);
		a.u16(0);
		a.u16(0);
		a.end(at);
		dataInfo(a);
		const size_t stbl = a.begin("stbl");
		const size_t stsd = a.begin("stsd");
		a.u32(0);
		a.u32(1);
		const size_t entry = a.begin("sowt");
		a.zeros(6);
		a.u16(1);			// data reference
		a.u16(0);			// version
		a.u16(0);			// revision
		a.u32(0);			// vendor
		a.u16(2);			// channels
		a.u16(16);			// bits
		a.u16(0);			// compression
		a.u16(0);			// packet size
		a.u32(rate << 16);
		a.end(entry);
		a.end(stsd);
		sampleTables(a, audio, 1, 4);
		a.end(stbl);
		a.end(minf);
		a.end(mdia);
		a.end(trak);
	}
	a.end(moov);

	const uint64_t mdatSize = pos - mdatAt;
	write(a.d.data(), a.d.size());
	Atoms size;
	size.u64(mdatSize);
	// (the header is at the very start, so a plain long reaches it)
	if (std::fseek(file, long(mdatAt + 8), SEEK_SET) != 0 || std::fwrite(size.d.data(), 1, 8, file) != 8)
		failed = true;
	if (std::fclose(file) != 0)
		failed = true;
	file = nullptr;
	if (failed) {
		error = "could not write " + movPath;
		return false;
	}
	return true;
}

bool VideoWriter::close(std::string& error)
{
	if (!isOpen()) {
		error = "no video is open";
		return false;
	}
	const std::string kind = m->kind;
	m->kind.clear();	// closed, whatever happens next
	if (kind == "png") {
		if (m->failed) error = "could not write " + m->pattern;
		return !m->failed;
	}
	if (m->frames == 0) {
		std::fclose(m->file);
		m->file = nullptr;
		std::error_code ec;
		fs::remove(m->movPath, ec);
		error = "no frames were recorded";
		return false;
	}
	if (!m->finishMov(error))
		return false;
	if (kind != "ffmpeg")
		return true;

	std::vector<std::string> args = { "ffmpeg", "-loglevel", "error", "-y", "-i", m->movPath };
	const std::string ext = lowerExtension(m->path);
	if (ext == ".gif") {
		args.insert(args.end(), { "-an" });
	} else {
		// H.264 and VP9 want even sizes
		args.insert(args.end(), { "-vf", "pad=ceil(iw/2)*2:ceil(ih/2)*2", "-pix_fmt", "yuv420p" });
	}
	args.push_back(m->path);
	std::string output;
	const int code = runProcess(args, &output);
	std::error_code ec;
	fs::remove(m->movPath, ec);
	if (code != 0) {
		error = "ffmpeg failed" + (output.empty() ? std::string() : ": " + output);
		return false;
	}
	return true;
}

bool VideoWriter::isOpen() const { return !m->kind.empty(); }
size_t VideoWriter::frames() const { return m->frames; }
bool VideoWriter::takesAudio() const { return (m->kind == "mov" || m->kind == "ffmpeg") && m->options.audioRate > 0 && m->file; }
const std::string& VideoWriter::kind() const { return m->kind; }

// ---------------------------------------------------------------------------
// contact sheets
// ---------------------------------------------------------------------------

void drawLabel(std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, int x, int y, const std::string& text, int scale)
{
	if (text.empty() || scale < 1 || rgba.size() < size_t(width) * height * 4)
		return;
	const int pad = 2 * scale;
	const int w = int(text.size()) * 6 * scale - scale + 2 * pad;
	const int h = 7 * scale + 2 * pad;
	auto put = [&](int px, int py, uint8_t r, uint8_t g, uint8_t b, float alpha) {
		if (px < 0 || py < 0 || px >= int(width) || py >= int(height))
			return;
		uint8_t* p = &rgba[(size_t(py) * width + size_t(px)) * 4];
		p[0] = uint8_t(p[0] + (r - p[0]) * alpha);
		p[1] = uint8_t(p[1] + (g - p[1]) * alpha);
		p[2] = uint8_t(p[2] + (b - p[2]) * alpha);
		p[3] = 255;
	};
	for (int py = 0; py < h; ++py)
		for (int px = 0; px < w; ++px)
			put(x + px, y + py, 0, 0, 0, 0.65f);
	int cx = x + pad;
	for (char c : text) {
		for (const Glyph& g : kGlyphs) {
			if (g.c != c)
				continue;
			for (int row = 0; row < 7; ++row)
				for (int col = 0; col < 5; ++col)
					if (g.rows[row] & (0x10 >> col))
						for (int sy = 0; sy < scale; ++sy)
							for (int sx = 0; sx < scale; ++sx)
								put(cx + col * scale + sx, y + pad + row * scale + sy, 255, 255, 255, 1.f);
		}
		cx += 6 * scale;
	}
}

bool composeSheet(const std::vector<SheetFrame>& frames, int columns, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height)
{
	if (frames.empty())
		return false;
	const uint32_t fw = frames[0].width, fh = frames[0].height;
	for (const SheetFrame& f : frames)
		if (f.width != fw || f.height != fh || fw == 0 || fh == 0 || f.rgba.size() < size_t(fw) * fh * 4)
			return false;
	const uint32_t n = uint32_t(frames.size());
	uint32_t cols = columns > 0 ? uint32_t(columns) : uint32_t(std::ceil(std::sqrt(double(n))));
	cols = std::min(cols, n);
	const uint32_t rows = (n + cols - 1) / cols;
	const uint32_t gap = 2;
	// in 64 bits first: a sheet too large to be a PNG (stb counts bytes in
	// an int) is refused rather than wrapped around
	const uint64_t wide = uint64_t(cols) * fw + uint64_t(cols - 1) * gap;
	const uint64_t tall = uint64_t(rows) * fh + uint64_t(rows - 1) * gap;
	if (wide > kMaxPictureSide || tall > kMaxPictureSide)
		return false;
	width = uint32_t(wide);
	height = uint32_t(tall);
	rgba.assign(size_t(width) * height * 4, 0);
	for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
	for (uint32_t i = 0; i < n; ++i) {
		const uint32_t x0 = (i % cols) * (fw + gap), y0 = (i / cols) * (fh + gap);
		for (uint32_t y = 0; y < fh; ++y)
			std::memcpy(&rgba[(size_t(y0 + y) * width + x0) * 4], &frames[i].rgba[size_t(y) * fw * 4], size_t(fw) * 4);
		// a label stays inside its frame: the next one's picture starts there
		const int scale = fw >= 480 ? 2 : 1;
		const size_t fits = fw > 12 ? size_t(fw - 12) / size_t(6 * scale) : 0;
		drawLabel(rgba, width, height, int(x0) + 6, int(y0) + 6, frames[i].label.substr(0, fits), scale);
	}
	return true;
}

} // namespace fx
