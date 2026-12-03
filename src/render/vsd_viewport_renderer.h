#pragma once

// The "vsd" viewport backend: vsd-render draws the ground and the effect's
// solid meshes, lit by a shadow-casting key light, into an HDR image that it
// tonemaps; Renderer3D draws everything else (particles, see-through,
// skinned, unlit and emissive meshes, guide lines) into the same scene pass,
// so it is depth tested against the meshes and tonemapped with them. The
// finished image is copied into the viewport's rectangle of the window.

#include "render/viewport_renderer.h"

#include <memory>

namespace fx {

std::unique_ptr<ViewportRenderer> makeVsdViewportRenderer();

} // namespace fx
