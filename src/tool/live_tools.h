#pragma once

// The tools that work on an effect open in an editor window, over the local
// channel in core/live_ipc.h, instead of on its file.

#include "tool/tools.h"

#include <vector>

namespace fx::tool {

/// Adds editor_sessions, editor_state, editor_view, editor_capture,
/// editor_apply and editor_action. Their errors are { "code", "message", "revision"? } as text.
void addLiveTools(std::vector<Tool>& list);

/// For the result of a tool that wrote an effect: when a window has the file
/// open, says so under "openInEditor".
void noteOpenInEditor(json& result);

} // namespace fx::tool
