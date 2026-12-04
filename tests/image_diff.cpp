// image_diff A.png B.png [X0 Y0 X1 Y1]: prints how many pixels differ (any
// channel by more than 8 of 255), in the whole image or in the box given in
// fractions of its size. For the render tests, which run in CMake scripts.
#include <stb_image.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

int main(int argc, char** argv)
{
	if (argc != 3 && argc != 7) {
		std::fprintf(stderr, "usage: image_diff A.png B.png [X0 Y0 X1 Y1]\n");
		return 2;
	}
	int w[2], h[2], n;
	unsigned char* img[2];
	for (int i = 0; i < 2; ++i) {
		img[i] = stbi_load(argv[1 + i], &w[i], &h[i], &n, 4);
		if (!img[i]) {
			std::fprintf(stderr, "image_diff: cannot read %s\n", argv[1 + i]);
			return 2;
		}
	}
	if (w[0] != w[1] || h[0] != h[1]) {
		std::fprintf(stderr, "image_diff: %dx%d and %dx%d\n", w[0], h[0], w[1], h[1]);
		return 2;
	}
	double box[4] = { 0, 0, 1, 1 };
	if (argc == 7)
		for (int i = 0; i < 4; ++i) box[i] = std::atof(argv[3 + i]);
	const int x0 = std::clamp(int(box[0] * w[0]), 0, w[0]), x1 = std::clamp(int(box[2] * w[0]), 0, w[0]);
	const int y0 = std::clamp(int(box[1] * h[0]), 0, h[0]), y1 = std::clamp(int(box[3] * h[0]), 0, h[0]);
	long count = 0;
	for (int y = y0; y < y1; ++y)
		for (int x = x0; x < x1; ++x) {
			const unsigned char* a = img[0] + (size_t(y) * w[0] + x) * 4;
			const unsigned char* b = img[1] + (size_t(y) * w[0] + x) * 4;
			for (int c = 0; c < 4; ++c)
				if (std::abs(int(a[c]) - int(b[c])) > 8) { ++count; break; }
		}
	std::printf("%ld\n", count);
	stbi_image_free(img[0]);
	stbi_image_free(img[1]);
	return 0;
}
