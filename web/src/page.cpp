#include "page.h"

#include <emscripten/emscripten.h>
#include <emscripten/html5.h>

namespace fx::web {

namespace {
AudioEngine* gAudio = nullptr;
bool gLost = false;
}

void followVisibility(AudioEngine& audio)
{
	gAudio = &audio;
	emscripten_set_visibilitychange_callback(nullptr, false, [](int, const EmscriptenVisibilityChangeEvent* e, void*) {
		if (!gLost) gAudio->hold(e->hidden);
		return false;
	});
}

void graphicsLost()
{
	if (gLost) return;
	gLost = true;
	emscripten_pause_main_loop();
	if (gAudio) gAudio->hold(true);
	EM_ASM({ if (Module.graphicsLost) Module.graphicsLost(); });
}

} // namespace fx::web
