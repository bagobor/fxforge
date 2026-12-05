#pragma once

// A vertex of a coloured line (gizmos, grids, a game's map lines), apart from
// the Vulkan renderer so that code without Vulkan can build line lists.

#include <glm/glm.hpp>

namespace fx {

struct LineVertex {
	glm::vec3 pos;
	glm::vec4 color;
};

} // namespace fx
