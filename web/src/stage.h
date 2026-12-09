#pragma once

// What the native viewport draws around an effect, for the browser builds:
// vsd-render's dark ground plane (it hides whatever falls below it) and a
// grid on it. The player and the editor both use these.

#include <core/model.h>
#include <core/player.h>
#include <render/line_vertex.h>

#include <memory>
#include <vector>

namespace fx::web {

/// A 20 m ground square at y = 0, its material as vsd's ground.
std::shared_ptr<const fx::Model> groundModel();

/// Puts the ground first in `list`, where the planner takes it as a lit
/// solid mesh, as vsd-render would.
void addGround(fx::RenderList& list, const std::shared_ptr<const fx::Model>& ground);

/// A 20 m grid, 1 m apart, brighter on the axes, a hair above the ground.
void addGrid(std::vector<fx::LineVertex>& out);

} // namespace fx::web
