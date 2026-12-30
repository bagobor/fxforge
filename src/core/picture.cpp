#include "core/picture.h"

#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace fx {

namespace {

/// A box blur along rows and then along columns, over 2 * radius + 1 pixels
/// (fewer at the edges). Three channels.
std::vector<float> blurred(const Picture& p, int radius)
{
	const int w = int(p.width), h = int(p.height);
	std::vector<float> rows(size_t(w) * size_t(h) * 3), out(rows.size());
	auto pass = [&](int length, int lines, auto&& in, auto&& to) {
		for (int line = 0; line < lines; ++line) {
			for (int c = 0; c < 3; ++c) {
				double sum = 0.0;
				int n = 0;
				for (int i = 0; i < std::min(radius, length); ++i, ++n) sum += double(in(line, i, c));
				for (int i = 0; i < length; ++i) {
					if (i + radius < length) { sum += double(in(line, i + radius, c)); ++n; }
					if (i - radius - 1 >= 0) { sum -= double(in(line, i - radius - 1, c)); --n; }
					to(line, i, c) = float(sum / n);
				}
			}
		}
	};
	pass(w, h, [&](int y, int x, int c) { return p.rgba[(size_t(y) * size_t(w) + size_t(x)) * 4 + size_t(c)]; },
		[&](int y, int x, int c) -> float& { return rows[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(c)]; });
	pass(h, w, [&](int x, int y, int c) { return rows[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(c)]; },
		[&](int x, int y, int c) -> float& { return out[(size_t(y) * size_t(w) + size_t(x)) * 3 + size_t(c)]; });
	return out;
}

int furthest(const uint8_t* a, const uint8_t* b)
{
	return std::max({ std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2]) });
}

} // namespace

bool loadPicture(const std::string& path, Picture& out, std::string& error)
{
	int w = 0, h = 0, n = 0;
	stbi_uc* px = stbi_load(path.c_str(), &w, &h, &n, 4);
	if (!px) {
		error = "could not read the picture " + path + ": " + (stbi_failure_reason() ? stbi_failure_reason() : "unknown format");
		return false;
	}
	out.width = uint32_t(w);
	out.height = uint32_t(h);
	out.rgba.assign(px, px + size_t(w) * size_t(h) * 4);
	stbi_image_free(px);
	for (size_t i = 0; i < out.rgba.size(); i += 4) {
		const unsigned alpha = out.rgba[i + 3];
		if (alpha == 255) continue;
		for (size_t c = 0; c < 3; ++c) out.rgba[i + c] = uint8_t(out.rgba[i + c] * alpha / 255);
		out.rgba[i + 3] = 255;
	}
	return true;
}

Picture resized(const Picture& from, uint32_t width, uint32_t height)
{
	if (!from.valid() || width == 0 || height == 0) return {};
	if (from.width == width && from.height == height) return from;
	Picture out;
	out.width = width;
	out.height = height;
	out.rgba.resize(size_t(width) * height * 4);
	const double sx = double(from.width) / width, sy = double(from.height) / height;
	for (uint32_t y = 0; y < height; ++y) {
		const double top = y * sy, bottom = std::min(double(from.height), (y + 1) * sy);
		for (uint32_t x = 0; x < width; ++x) {
			const double left = x * sx, right = std::min(double(from.width), (x + 1) * sx);
			double sum[4] = {}, area = 0.0;
			for (uint32_t v = uint32_t(top); v < from.height && v < bottom; ++v) {
				const double tall = std::min(bottom, v + 1.0) - std::max(top, double(v));
				for (uint32_t u = uint32_t(left); u < from.width && u < right; ++u) {
					const double part = tall * (std::min(right, u + 1.0) - std::max(left, double(u)));
					const uint8_t* p = &from.rgba[(size_t(v) * from.width + u) * 4];
					for (int c = 0; c < 4; ++c) sum[c] += part * p[c];
					area += part;
				}
			}
			uint8_t* p = &out.rgba[(size_t(y) * width + x) * 4];
			for (int c = 0; c < 4; ++c) p[c] = uint8_t(std::clamp(sum[c] / std::max(area, 1e-9) + 0.5, 0.0, 255.0));
		}
	}
	return out;
}

PictureDifference compare(const Picture& a, const Picture& b)
{
	PictureDifference d;
	if (!a.valid() || !b.valid() || a.width != b.width || a.height != b.height) return d;
	const size_t n = size_t(a.width) * a.height;
	size_t changed = 0;
	double sum = 0.0, squares = 0.0, meanA[3] = {}, meanB[3] = {};
	int left = int(a.width), top = int(a.height), right = -1, bottom = -1;
	for (size_t i = 0; i < n; ++i) {
		const uint8_t *p = &a.rgba[i * 4], *q = &b.rgba[i * 4];
		for (int c = 0; c < 3; ++c) {
			const int off = std::abs(p[c] - q[c]);
			sum += off;
			squares += double(off) * off;
			meanA[c] += p[c];
			meanB[c] += q[c];
		}
		if (furthest(p, q) > 8) {
			++changed;
			const int x = int(i % a.width), y = int(i / a.width);
			left = std::min(left, x);
			right = std::max(right, x);
			top = std::min(top, y);
			bottom = std::max(bottom, y);
		}
	}
	d.changed = float(double(changed) / double(n));
	d.mean = float(sum / double(n * 3));
	d.rms = float(std::sqrt(squares / double(n * 3)));
	for (int c = 0; c < 3; ++c) {
		d.meanA[c] = float(meanA[c] / double(n));
		d.meanB[c] = float(meanB[c] / double(n));
	}
	if (changed) {
		d.boxX = left;
		d.boxY = top;
		d.boxW = right - left + 1;
		d.boxH = bottom - top + 1;
	}
	// a fiftieth of the picture's width each way: 8 pixels of 400
	const int radius = std::max(1, int(a.width) / 50);
	const std::vector<float> pa = blurred(a, radius), pb = blurred(b, radius);
	squares = 0.0;
	for (size_t i = 0; i < pa.size(); ++i) squares += double(pa[i] - pb[i]) * double(pa[i] - pb[i]);
	d.blurredRms = float(std::sqrt(squares / double(pa.size())));
	return d;
}

Picture differencePicture(const Picture& a, const Picture& b, float gain)
{
	if (!a.valid() || !b.valid() || a.width != b.width || a.height != b.height) return {};
	Picture out;
	out.width = a.width;
	out.height = a.height;
	out.rgba.resize(size_t(a.width) * a.height * 4);
	for (size_t i = 0; i < out.rgba.size(); i += 4) {
		const uint8_t v = uint8_t(std::min(255.f, float(furthest(&a.rgba[i], &b.rgba[i])) * gain));
		out.rgba[i] = out.rgba[i + 1] = out.rgba[i + 2] = v;
		out.rgba[i + 3] = 255;
	}
	return out;
}

} // namespace fx
