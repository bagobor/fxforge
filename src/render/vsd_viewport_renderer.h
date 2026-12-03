#pragma once

// The "vsd" viewport backend: vsd-render draws the ground and the effect's
// solid and glass meshes, lit by a shadow-casting key light, into an image of
// its own; then Renderer3D draws everything else (particles, see-through,
// skinned, unlit and emissive meshes, guide lines) over it in display
// colours, as the classic backend draws them in the window, depth tested
// against vsd's solid meshes and ground. The finished image is copied into
// the viewport's rectangle of the window.

#include "render/viewport_renderer.h"

#include <memory>

namespace fx {

std::unique_ptr<ViewportRenderer> makeVsdViewportRenderer();

} // namespace fx
