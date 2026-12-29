#pragma once
// The tools an iteration runs on: two versions side by side, a property at
// several values, and what an effect costs to draw.

#include "tool/tools.h"

#include <vector>

namespace fx::tool {

/// Holds what fxplay --cost reports against limits by metric. Returns
/// [{metric, limit, value, ok}] in the metrics' order; throws ToolError for a
/// limit that is not a number, or on something that is not measured.
json checkBudget(const json& cost, const json& budget);

void addStudyTools(std::vector<Tool>& list);

} // namespace fx::tool
