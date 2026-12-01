#include "editor/image_write.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace fx {

bool writePng(const std::string& path, const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height)
{
	if (rgba.size() < size_t(width) * height * 4)
		return false;
	return stbi_write_png(path.c_str(), int(width), int(height), 4, rgba.data(), int(width * 4)) != 0;
}

} // namespace fx
