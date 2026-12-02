# FX Forge

[![CI](https://github.com/bagobor/fxforge/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/bagobor/fxforge/actions/workflows/ci.yml)
[![License: MIT OR Apache-2.0](https://img.shields.io/badge/license-MIT%20OR%20Apache--2.0-blue.svg)](#license)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg?logo=cplusplus)
![Vulkan](https://img.shields.io/badge/Vulkan-1.1-AC162C.svg?logo=vulkan)
![Platforms](https://img.shields.io/badge/platforms-Linux%20%7C%20macOS%20%7C%20Windows-lightgrey.svg)

A game effects editor. An effect is a set of tracks on one timeline:

- **Particles**: CPU emitters with point, sphere, ring, cone and box shapes, plus curves for rate, size and colour over life.
- **Baked particles**: a particle simulation recorded to a `.fxbake` cache and played back frame by frame.
- **Meshes**: glTF 2.0 models with node animation and skinning, blending two clips.
- **Sounds**: WAV, MP3 or FLAC files with a volume curve.
- **Events**: named keys with a payload string, reported to the game when playback crosses them.

Every track has a weight curve, fade in and fade out, a tint, a render blend mode (alpha, additive, premultiplied, multiply) and an animated transform.

It is written in C++20. Rendering uses Vulkan, and the UI uses [gamegui](https://github.com/bagobor/gamegui) with its Vulkan render device.

![Fire fountain: a dynamic emitter next to its baked twin, colour-over-life curve](docs/fire_fountain.png)

![Tentacle summon: skinned glTF tentacles blending two clips, the clip blend curve](docs/tentacle_summon.png)

![Arcane burst: crystal mesh, shockwave, burst sparks with size over life, events](docs/arcane_burst.png)

## Build

You need CMake 3.24 or newer, Ninja, a C++20 compiler, the Vulkan SDK (on macOS, MoltenVK) and `glslangValidator`. All other dependencies are fetched by CMake: gamegui, GLFW, glm, nlohmann/json, cgltf, stb, miniaudio and doctest.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
```

```bash
ninja -C build
```

```bash
./build/fxcore_tests
```

`-DFXFORGE_BUILD_EDITOR=OFF` builds only the runtime library `fxcore` and its tests, with no GPU or UI.

## Run

```bash
./build/fxforge samples/effects/fire_fountain.fxeffect
```

### Panels

- **Toolbar**: icon buttons for New, Open (a menu of effects), Save, Undo/Redo, Play/Pause, Stop, Track (add one), Duplicate, Delete, Bake, Unbake. Buttons that can't run now are dimmed.
- **Viewport**:
  - Left drag orbits. Shift-drag, right drag or middle drag pans. The wheel zooms.
  - F frames the effect and G toggles the grid.
  - A view gizmo in the top-right corner shows the world axes, in the style of [ImViewGuizmo](https://github.com/Ka1serM/ImViewGuizmo).
    - Click an axis ball to look from that side; clicking the ball you already look from flips to the opposite side.
    - Drag the widget to orbit.
    - Drag the buttons under it to zoom or pan, which helps on a trackpad.
  - A transform gizmo sits on the selected track, in the style of [ImGuizmo](https://github.com/CedricGuillemet/ImGuizmo). It has arrows, plane squares and a centre handle for moving; rings for rotating; and boxes and a centre handle for scaling. It stays the same size on screen.
  - The buttons in the corner pick Move, Rotate or Scale, World or Local axes, and Snap. Snap steps are 0.1 units, 15° and 0.1×. Holding cmd while dragging flips snapping for that drag.
  - Dragging a handle edits the track's position, rotation or scale. If the property is animated, the drag keys it at the playhead. One drag is one undo step.
  - On particle emitters, diamond handles drag the shape's radius, cone angle and box size.
  - The overlay shows stats, track problems and the events as they fire.
- **Timeline**:
  - Click or drag the ruler to scrub.
  - Drag a clip to move it, or drag its edges to trim it. Edits snap to 1/60 s; hold shift to turn snapping off.
  - E and S toggle a track's enable and solo.
  - Drag event markers to move them, and double-click an event track to add one.
  - Alt-drag pans and the wheel zooms.
  - Right-click a track for duplicate, delete, move, bake and unbake.
- **Inspector**:
  - Drag a number to scrub it, or click it to type. Alt+wheel steps a value.
  - The `...` button lists choices and files.
  - The ◇ diamond keys the value at the playhead; shift-click clears the keys.
  - Click a property's label to edit its curve.
- **Curves**:
  - Drag keys to move them; hold cmd to keep a key's time.
  - Double-click to add a key.
  - Right-click for interpolation (step, linear, smooth), delete, clear and fit.

### Shortcuts

| Key | Action |
|---|---|
| Space | Play / pause |
| Home | Stop |
| ← / → | Step 1/30 s (shift: 0.25 s) |
| Cmd+Z | Undo |
| Shift+Cmd+Z | Redo |
| Cmd+S | Save |
| Cmd+O | Open |
| Cmd+N | New |
| Cmd+D | Duplicate |
| Cmd+B | Bake |
| Delete | Remove the selected key, else the selected event, else the selected track |
| W / E / R | Gizmo: move / rotate / scale |
| X | Gizmo: world / local axes |
| Cmd while dragging | Gizmo: flip snapping for this drag |
| 1 / 3 / 7 | View from the front / right / top (shift: back / left / bottom) |

### Baking

Select a particle track and press **Bake**. This writes `<effect>_<track>.fxbake` next to the saved effect and turns the track into a baked track. **Unbake** turns it back into the emitter it came from.

### Command line

Command-line runs can be repeated exactly, for captures and checks:

```bash
./build/fxforge samples/effects/arcane_burst.fxeffect --time 0.6 --select 2 --curve emitter.sizeOverLife --screenshot out.png
```

| Option | What it does |
|---|---|
| `--time T` | Seek to T seconds |
| `--play` | Start playing |
| `--select N` | Select track N |
| `--curve ID` | Show property ID in the curve editor |
| `--cmd NAME` | Run an editor command after loading, e.g. `bake`, `save`, `gizmo-rotate`, `gizmo-scale`, `gizmo-space`, `gizmo-snap`, or `view-front` (also `back`, `left`, `right`, `top`, `bottom`). Repeatable. |
| `--frames N` | Quit after N frames |
| `--screenshot F.png` | Save the last frame |
| `--mute` | No audio |
| `--width W --height H` | Window size |
| `--validation` | Turn on the Vulkan validation layers. With Homebrew, also set `DYLD_LIBRARY_PATH=/opt/homebrew/lib`. |
| `--input "steps"` | Scripted mouse and keys, separated by `;`: `click X Y [B] [mods]`, `dbl X Y`, `move X Y`, `down B`, `up B`, `scroll D`, `key NAME [shift cmd alt]`, `type TEXT`, `wait N`, `shot F.png`. Coordinates are in window units. |

Timed runs (`--frames` or `--screenshot`) step at a fixed 1/60 s. They don't take the keyboard focus and they ignore real input.

## Layout

| Path | Contents |
|---|---|
| `src/core` | `fxcore`, the runtime with no GPU dependency: effect model and JSON, curves, particle simulation, baking, glTF loading and skinning, player, audio, property reflection |
| `src/render` | `fxrender`: Vulkan context, the 3D renderer (meshes, particles, lines) and shaders |
| `src/editor` | `fxforge`, the app: gamegui host, timeline, curve editor, inspector, viewport |
| `data` | The editor's gamegui layout, menu script and fonts. gamegui's own skin is used from its source tree. |
| `samples` | Three effects with their models, sounds and baked cache. `tools/gen_samples.py` regenerates them. |
| `tests` | doctest unit tests for `fxcore` |
| `docs/DESIGN.md` | Design notes |

## Known limits

- Tested on macOS (Apple silicon, MoltenVK) only.
- Particles are simulated on the CPU, and a seek re-simulates from the start of the track.
- Meshes are drawn with simple lighting and no shadows.
- Mesh textures come from glTF base colour textures only.
- No HDR. Over-bright colours are compressed per mesh, and additive particles clip.
- gamegui's `Renderer::drawLine` treats its points as separate pairs and reads past the end for more than two points. The editor works around this by drawing polylines one segment at a time.

## License

FX Forge is licensed under either of

- the Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE)), or
- the MIT licence ([LICENSE-MIT](LICENSE-MIT)),

at your option. Unless you state otherwise, any contribution you submit for inclusion in
FX Forge is dual licensed as above, without additional terms.

Fetched dependencies, including gamegui and its DejaVu Sans font, keep their own licenses.
