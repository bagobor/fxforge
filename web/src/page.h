#pragma once

// What the page does to the program outside the frames: its tab is hidden,
// or the browser takes the graphics away.

#include <core/audio.h>

namespace fx::web {

/// Holds `audio` while the tab is hidden: no animation frames come then, so
/// nothing would end a looping sound. Call once; `audio` outlives the page.
void followVisibility(AudioEngine& audio);

/// The WebGPU device or the WebGL context is gone, and all that was made with
/// it: stops the frames and the sound and tells the page
/// (Module.graphicsLost), which asks for a reload.
void graphicsLost();

} // namespace fx::web
