// fxforge [effect.fxeffect] [options]: the editor.
//
// Run with --help for the options. Besides opening a window it can be
// scripted: --cmd runs editor commands, --input plays mouse and keyboard
// steps, --screenshot and --record save what the window shows, and
// --headless does all of it offscreen, with no display.
//
// To see an effect without the editor around it use fxplay; to read and
// change effect files without a GPU use fxtool (also an MCP server).

#include "core/version.h"
#include "core/video.h"
#include "editor/editor_app.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace {

void usage()
{
	std::cout <<
		"usage: fxforge [effect.fxeffect] [options]\n"
		"\n"
		"after loading:\n"
		"  --time T             seek to T seconds\n"
		"  --play               start playing\n"
		"  --select N           select track N (from 0)\n"
		"  --curve ID           show property ID in the curve editor\n"
		"  --cmd NAME           run an editor command (repeatable); see --list-commands.\n"
		"                       \"NAME ARGUMENT\" gives it one, as in \"export-godot FOLDER\"\n"
		"  --camera \"X Y Z D YAW PITCH\"  look at X Y Z from D units away, angles in\n"
		"                       degrees, instead of framing the effect\n"
		"\n"
		"timed runs (fixed time steps, real mouse and keyboard ignored):\n"
		"  --frames N           quit after N frames\n"
		"  --seconds S          quit after S seconds of frames\n"
		"  --input \"STEPS\"      scripted input, ';'-separated, one step a frame:\n"
		"                       move X Y | down B | up B | click X Y [B] [mods] |\n"
		"                       dbl X Y | scroll D | key NAME [shift|cmd|ctrl|alt] |\n"
		"                       keydown NAME | keyrepeat NAME | keyup NAME (held) |\n"
		"                       type TEXT | wait N | shot FILE.png |\n"
		"                       copy FROM TO | reload [SECONDS] (next shader cook)\n"
		"                       (window units; B 0 left, 1 right, 2 middle)\n"
		"  --screenshot F.png   save the last frame (implies --frames 5 and --mute)\n"
		"  --record OUT         a video of the run: OUT.mov (built in, with sound),\n"
		"                       .mp4/.webm/.gif (through ffmpeg), a folder or\n"
		"                       f_%04d.png; needs --frames, --seconds or --input\n"
		"  --fps N              frame rate of the video (default 30)\n"
		"  --headless           no window: draw offscreen; needs no display\n"
		"  --scale F            headless: pixels per window unit (default 1)\n"
		"\n"
		"other:\n"
		"  --width W --height H window size (default 1440x900)\n"
		"  --renderer NAME      viewport backend: vsd (the default) or classic\n"
		"  --mute               no audio\n"
		"  --listen             let local clients (fxtool's editor_* tools) read and\n"
		"                       change the open effect; on in a window that stays\n"
		"                       open. With --headless and no --frames: until killed\n"
		"  --no-listen          do not\n"
		"  --no-dialogs         the editor's own menus in place of the system's file\n"
		"                       dialogs (timed and headless runs never show one)\n"
		"  --validation         enable the Vulkan validation layers\n"
		"  --shader-dir DIR     reload the shaders from DIR/fx.slang when it changes\n"
		"                       (default: the source tree's, in interactive runs;\n"
		"                       timed runs and scripts take changes only at\n"
		"                       `reload` steps; hot-reload builds only)\n"
		"  --list-commands      print the editor commands and quit\n"
		"  --version\n"
		"  -h, --help\n"
		"\n"
		"exit codes: 0 done, 1 something failed, 2 bad arguments\n"
		"see also: fxplay (the effect alone: stills, contact sheets, video),\n"
		"          fxtool (inspect and edit effect files; MCP server)\n";
}

} // namespace

int main(int argc, char** argv)
{
	fx::EditorOptions o;
	float seconds = 0.f;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		auto next = [&]() -> const char* {
			if (i + 1 >= argc) {
				std::cerr << "fxforge: " << a << " needs a value\n";
				std::exit(2);
			}
			return argv[++i];
		};
		if (a == "--time") o.time = float(std::atof(next()));
		else if (a == "--play") o.play = true;
		else if (a == "--select") o.select = std::atoi(next());
		else if (a == "--curve") o.curve = next();
		else if (a == "--cmd") o.commands.emplace_back(next());
		else if (a == "--frames") o.frames = std::atoi(next());
		else if (a == "--screenshot") o.screenshot = next();
		else if (a == "--mute") o.mute = true;
		else if (a == "--width") o.width = std::atoi(next());
		else if (a == "--height") o.height = std::atoi(next());
		else if (a == "--validation") o.validation = true;
		else if (a == "--headless") o.headless = true;
		else if (a == "--no-dialogs") o.noDialogs = true;
		else if (a == "--listen") o.listen = true;
		else if (a == "--no-listen") o.listen = false;
		else if (a == "--scale") o.scale = float(std::atof(next()));
		else if (a == "--record") o.record = next();
		else if (a == "--fps") o.fps = std::atoi(next());
		else if (a == "--seconds") seconds = float(std::atof(next()));
		else if (a == "--list-commands") {
			for (const auto& [name, what] : fx::EditorApp::commandList())
				std::printf("%-14s %s\n", name.c_str(), what.c_str());
			return 0;
		} else if (a == "--version") {
			std::cout << "fxforge " FXFORGE_VERSION "\n";
			return 0;
		}
		else if (a == "--renderer") o.renderer = next();
		else if (a == "--shader-dir") o.shaderDir = next();
		else if (a == "--camera") {
			const char* v = next();
			if (std::sscanf(v, "%f %f %f %f %f %f", &o.cameraTarget.x, &o.cameraTarget.y, &o.cameraTarget.z,
					&o.cameraDistance, &o.cameraYaw, &o.cameraPitch) != 6) {
				std::cerr << "fxforge: --camera needs \"X Y Z DIST YAW PITCH\"\n";
				return 2;
			}
			o.camera = true;
		}
		else if (a == "--input") {
			// steps separated by ';'
			std::string all = next(), step;
			for (char c : all) {
				if (c == ';') { if (step.find_first_not_of(' ') != std::string::npos) o.input.push_back(step); step.clear(); }
				else step += c;
			}
			if (step.find_first_not_of(' ') != std::string::npos) o.input.push_back(step);
		}
		else if (a == "-h" || a == "--help") {
			usage();
			return 0;
		} else if (!a.empty() && a[0] == '-') {
			std::cerr << "fxforge: unknown option " << a << "\n";
			usage();
			return 2;
		} else {
			o.effect = a;
		}
	}
	if (!o.record.empty()) {
		if (fx::VideoWriter::kindOf(o.record).empty()) {
			std::cerr << "fxforge: --record takes .mov, .mp4, .webm, .mkv, .gif, a folder/ or frame_%04d.png\n";
			return 2;
		}
		if (o.fps < 1 || o.fps > 240) {
			std::cerr << "fxforge: --fps takes 1 to 240\n";
			return 2;
		}
	}
	if (seconds > 0.f)
		o.frames = std::max(o.frames, int(seconds * float(o.record.empty() ? 60 : o.fps) + 0.5f));
	if (!o.record.empty() && o.frames <= 0) {
		if (o.input.empty()) {
			std::cerr << "fxforge: --record needs --frames N, --seconds S or --input to say how long\n";
			return 2;
		}
		o.frames = 1;	// as long as the scripted input
	}
	if (!o.screenshot.empty() && o.frames <= 0)
		o.frames = 5;
	// offscreen there is nobody to close the window: the run is timed, unless
	// clients are to talk to it; then it stays up until it is killed
	if (o.headless && o.frames <= 0 && !o.listen.value_or(false))
		o.frames = o.input.empty() ? 5 : 1;

	fx::EditorApp app;
	return app.run(o);
}
