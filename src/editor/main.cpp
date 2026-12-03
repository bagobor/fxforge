// fxforge [effect.fxeffect] [options]
//
//   --time T            seek to T seconds after loading
//   --play              start playing
//   --select N          select track N (from 0)
//   --curve ID          show property ID in the curve editor
//   --cmd NAME          run an editor command after loading (repeatable),
//                       e.g. bake, save, duplicate
//   --frames N          quit after N frames (fixed 1/60 s steps)
//   --screenshot F.png  save the last frame (implies --frames 5 and --mute)
//   --mute              no audio
//   --width W --height H
//   --validation        enable the Vulkan validation layers
//   --renderer NAME     viewport backend: vsd (the default) or classic
//   --input "STEPS"     scripted input, ';'-separated (see EditorOptions::input)
//   --camera "X Y Z D YAW PITCH"  look at X Y Z from D units away, yaw and
//                       pitch in degrees, instead of framing the effect

#include "editor/editor_app.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace {

void usage()
{
	std::cout << "usage: fxforge [effect.fxeffect] [--time T] [--play] [--select N] [--curve ID]\n"
				 "               [--cmd NAME]... [--frames N] [--screenshot out.png] [--mute]\n"
				 "               [--width W] [--height H] [--validation] [--input \"steps\"]\n"
				 "               [--renderer vsd|classic]\n"
				 "               [--camera \"X Y Z DIST YAW PITCH\"]\n";
}

} // namespace

int main(int argc, char** argv)
{
	fx::EditorOptions o;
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
		else if (a == "--renderer") o.renderer = next();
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
	if (!o.screenshot.empty() && o.frames <= 0)
		o.frames = 5;

	fx::EditorApp app;
	return app.run(o);
}
