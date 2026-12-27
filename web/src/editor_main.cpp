// fxedit: the FX Forge editor in a browser page (web/editor.html). It opens a
// sample effect (?effect=NAME) or a new one, and draws with WebGPU or
// WebGL 2 (backend.h). Files live in the page's own file system: the
// samples at /samples, uploads and new effects in /uploads, the working
// folder. Saving also hands the file to the page to download.

#include "web_gpu.h"

#include "editor/editor_app.h"

#include <emscripten/emscripten.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace {

fx::EditorApp* g_app = nullptr;

/// A sample's name: letters, digits and underscores only.
bool sampleName(const std::string& s)
{
	return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '_'; });
}

} // namespace

extern "C" {

/// Runs an editor command, as the toolbar and the menus do ("open PATH",
/// "save", "play"...). The first word is the command, the rest its argument.
EMSCRIPTEN_KEEPALIVE void fxedit_command(const char* line)
{
	if (!g_app || !line) return;
	const std::string c = line;
	const size_t space = c.find(' ');
	if (space == std::string::npos) g_app->command(c);
	else g_app->command(c.substr(0, space), { c.substr(space + 1) });
}

/// Whether leaving the page would lose edits.
EMSCRIPTEN_KEEPALIVE int fxedit_unsaved() { return g_app && g_app->unsaved(); }

}

int main()
{
	std::error_code ec;
	std::filesystem::create_directories("/uploads", ec);
	std::filesystem::current_path("/uploads", ec);

	// The WebGPU device comes in a callback; the editor starts there and
	// runs on after main() returns.
	fx::web::requestWebGpu([](const std::string& gpuError) {
		if (!gpuError.empty()) std::cerr << "fxedit: " << gpuError << "\n";
		fx::EditorOptions o;
		char* first = (char*)EM_ASM_PTR({ return stringToNewUTF8(Module.firstEffect || ''); });
		const std::string name = first;
		free(first);
		if (sampleName(name)) o.effect = std::string(FXFORGE_SAMPLES_DIR) + "/effects/" + name + ".fxeffect";
		o.noDialogs = true;	// the editor's own menus: a page has no file dialogs
		o.listen = false;	// no local clients reach a page
		o.width = EM_ASM_INT({ return window.innerWidth; });
		o.height = EM_ASM_INT({ return window.innerHeight; });
		static fx::EditorApp app;
		g_app = &app;
		if (app.run(o) != 0) {
			g_app = nullptr;
			EM_ASM({ if (Module.editorFailed) Module.editorFailed(); });
			return;
		}
		EM_ASM({ if (Module.editorStarted) Module.editorStarted(); });
	});
	return 0;
}
