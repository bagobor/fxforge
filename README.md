# FX Forge

[![CI](https://github.com/bagobor/fxforge/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/bagobor/fxforge/actions/workflows/ci.yml)
[![License: MIT OR Apache-2.0](https://img.shields.io/badge/license-MIT%20OR%20Apache--2.0-blue.svg)](#license)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg?logo=cplusplus)
![Vulkan](https://img.shields.io/badge/Vulkan-1.1-AC162C.svg?logo=vulkan)
![Platforms](https://img.shields.io/badge/platforms-Linux%20%7C%20macOS%20%7C%20Windows-lightgrey.svg)

A game effects editor. An effect is a set of tracks on one timeline:

- **Particles**: CPU emitters, described under [Particles](#particles) below.
- **Baked particles**: a particle simulation recorded to a `.fxbake` cache and played back frame by frame.
- **Meshes**: glTF 2.0 models with node animation and skinning, blending two clips.
- **Sounds**: WAV, MP3 or FLAC files with a volume curve.
- **Events**: named keys with a payload string, reported to the game when playback crosses them.
- **Forces**: attractors, repulsers, vortices and wind that act on the particles of every track.
- **Colliders**: planes, spheres and boxes that particles bounce off.

An effect can be split into named **stages**, such as cast, fly and hit. A stage marked to loop repeats until the game asks for the next one (`Player::nextStage()`), and particles carry on across the laps. A loop can **crossfade**: the next lap starts that many seconds before the current one ends, and the two play together while the ending lap's emitters, meshes and sounds fade out and the new lap's fade in. Bursts and events still happen once a lap. The effect's own loop can crossfade the same way, so its particles carry on instead of starting over. A looping sound that spans the whole loop plays straight through the seam instead of restarting each lap.

Every track has a weight curve, fade in and fade out, and an animated transform. Tracks that draw also have a tint and a blend mode: alpha, additive, premultiplied, multiply, screen, subtract or cutout.

It is written in C++20. Rendering uses Vulkan, and the UI uses [gamegui](https://github.com/bagobor/gamegui) with its Vulkan render device. The 3D viewport goes through a small renderer interface with two backends: [vsd-render](https://github.com/bagobor/vsd-render) (the default: lit, shadowed, tonemapped HDR) and fxforge's own forward renderer (`classic`).

![Fire fountain: a dynamic emitter next to its baked twin, colour-over-life curve](docs/fire_fountain.png)

![Tentacle summon: skinned glTF tentacles blending two clips, the clip blend curve](docs/tentacle_summon.png)

![Arcane burst: frosted glass crystals, shockwave, burst sparks with size over life, events](docs/arcane_burst.png)

![Gravity well: mesh particles, a vortex and an attractor, floor and sphere colliders, the emitter radius curve](docs/gravity_well.png)

![Fireball: five stages (cast start, casting, cast out, flying, hit), two of them looping, here at the hit](docs/fireball.png)

## Particles

An emitter is set up in the inspector, section by section.

- **Emission**: a rate and a rate scale, both curves over the track's time, plus a burst that can repeat at an interval.
- **Shape**: point, sphere, hemisphere, cone, box, ring, torus, line, or the surface of a glTF model.
  - Radius, cone angle, arc and box size are curves over the track's time, so the shape can grow, open or sweep.
  - Sphere, hemisphere, box and torus can emit from their surface only.
  - Direction says where new particles head: as the shape says, outward, inward, up, or anywhere.
- **Motion**: lifetime, speed, gravity, drag and turbulence are curves over the track's time. Speed and spin also have curves over each particle's life.
- **Forces and collisions**: how strongly force tracks push these particles, whether they collide, and their collision radius.
- **Look**: size, colour and erosion over life, and a texture, which is a builtin one or an image file.
  - Mesh: a glTF model drawn for every particle instead of a sprite.
  - Orientation: facing the camera, along the velocity (with stretch), horizontal, or vertical. Mesh particles tumble, point along their velocity (+Y forward), lie flat (the model's +Z side up, its +Y along the ground, heading as a flat sprite does), or stand upright (+Y up). Spin turns flat and upright ones about the emitter's up axis.
- **Material**:
  - Shading is unlit, lit (sprites are lit as balls, meshes by their normals) or rim (bright at the silhouette, like a bubble).
  - Emissive adds glow to lit and rim particles.
  - A texture can be an atlas of tiles, played over the particle's life, picked at random per particle, or looped at a frame rate.
  - The builtin `flames` (churning fire that loops), `billow` (rolling smoke) and `puffs` textures are 4x4 atlases; `glow` is a soft halo and `scorch` a burn mark.
  - Erosion dissolves a particle from its faint parts, with a soft edge width.

Any value with a ◇ diamond can be keyed. Click its label to edit the curve.

### Forces and colliders

Forces and colliders are tracks, so they have a clip on the timeline, an animated transform and a weight. They act on the particles of every particle track while their clip plays. Solo does not switch them off.

- **Force**: attractor, repulser, vortex (around the track's Y axis) or wind (along its X axis).
  - Strength is a curve, scaled by the track's weight and fades.
  - Radius limits the reach; 0 means everywhere. Falloff is constant, linear or inverse square.
  - Absorb radius removes particles that come that close to the centre.
- **Collider**: a plane (solid below its local XZ plane), a sphere or a box.
  - Bounce and friction set how a particle leaves the surface.
  - Life loss takes a share of a particle's lifetime per hit; 1 kills it on contact.
  - Keep inside turns a sphere or box into a container, and flips the plane.

Baking a particle track records it with the forces and colliders of the effect.

## Build

You need CMake 3.24 or newer, Ninja, a C++20 compiler and the Vulkan SDK (on macOS, MoltenVK). All other dependencies are fetched by CMake: gamegui, slang-effects (which fetches the Slang compiler; its `sfxc` cooks the shaders), vsd-render, GLFW, glm, nlohmann/json, cgltf, stb, miniaudio and doctest.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
```

```bash
ninja -C build
```

```bash
./build/fxcore_tests
```

`-DFXFORGE_BUILD_EDITOR=OFF` builds only the runtime library `fxcore` and its tests, with no GPU or UI. `-DFXFORGE_VSD=OFF` leaves out vsd-render; the viewport then uses the classic renderer. To build against a local vsd-render checkout, add `-DFETCHCONTENT_SOURCE_DIR_VSD_RENDER=<path>`.

## Run

```bash
./build/fxforge samples/effects/fire_fountain.fxeffect
```

### Panels

- **Toolbar**: icon buttons for New, Open (a menu of effects), Save, Undo/Redo, Play/Pause, Stop, Next stage, Track (add one), Duplicate, Delete, Bake, Unbake. Buttons that can't run now are dimmed.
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
  - Diamond handles drag the selected emitter's radius, cone angle, box size and line length, a force's radius, and a collider's radius or box size.
  - Forces and colliders are drawn as outlines; the selected one is brighter.
  - The overlay shows stats, track problems and the events as they fire.
- **Timeline**:
  - Click or drag the ruler to scrub.
  - The stage strip under the ruler shows the stages; looping ones are coloured. Double-click it to add a stage at that time, drag a stage's left edge to move it, click a stage to select it and jump to it, and right-click for loop, delete and add. The stage's name, start, loop and crossfade are also in the effect's inspector, beside the effect's loop crossfade. A crossfade shows as lighter ends on its stage, and while one plays a fainter second playhead marks the lap fading in.
  - While playing, a looping stage repeats until N or Next stage moves on.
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
| N | Next stage |
| ← / → | Step 1/30 s (shift: 0.25 s) |
| Cmd+Z | Undo |
| Shift+Cmd+Z | Redo |
| Cmd+S | Save |
| Cmd+O | Open |
| Cmd+N | New |
| Cmd+D | Duplicate |
| Cmd+B | Bake |
| Delete | Remove the selected key, else the selected event, else the selected stage, else the selected track |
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
| `--camera "X Y Z D YAW PITCH"` | Look at X Y Z from D units away, at a yaw and pitch in degrees, instead of framing the effect |
| `--renderer NAME` | Viewport backend: `vsd` (the default) or `classic`. If vsd-render cannot start, the editor says so and uses `classic`. |
| `--validation` | Turn on the Vulkan validation layers. With Homebrew, also set `DYLD_LIBRARY_PATH=/opt/homebrew/lib`. |

The environment variable `FXFORGE_NO_MULTIVIEW=1` (or `true`, `yes`, `on`) leaves Vulkan multiview off, to test the shaders and shadows of devices without it.
| `--input "steps"` | Scripted mouse and keys, separated by `;`: `click X Y [B] [mods]`, `dbl X Y`, `move X Y`, `down B`, `up B`, `scroll D`, `key NAME [shift cmd alt]`, `type TEXT`, `wait N`, `shot F.png`. Coordinates are in window units. |

Timed runs (`--frames` or `--screenshot`) step at a fixed 1/60 s. They don't take the keyboard focus and they ignore real input.

## Layout

| Path | Contents |
|---|---|
| `src/core` | `fxcore`, the runtime with no GPU dependency: effect model and JSON, curves, particle simulation, baking, glTF loading and skinning, player, audio, property reflection |
| `src/render` | `fxrender`: Vulkan context, the viewport renderer interface (`viewport_renderer.h`), the vsd-render backend, the classic 3D renderer (meshes, particles, lines), and in `shaders/` its Slang shaders (`fx.slang`, the vsd backend's `blit.slang`) |
| `src/editor` | `fxforge`, the app: gamegui host, timeline, curve editor, inspector, viewport |
| `data` | The editor's gamegui layout, menu script and fonts. gamegui's own skin is used from its source tree. |
| `samples` | Five effects with their models, sounds and baked cache. `tools/gen_samples.py` regenerates them. |
| `tests` | doctest unit tests for `fxcore` |
| `docs/DESIGN.md` | Design notes |

## Known limits

- Tested on macOS (Apple silicon, MoltenVK) only.
- Particles are simulated on the CPU, and a seek re-simulates from the start of the track.
- Particles do not collide with each other or with mesh tracks, only with collider tracks.
- Alpha and premultiplied particles are sorted back to front within a track, not between tracks. Tracks draw in timeline order. Cutout particles, and alpha mesh particles, write depth instead.
- Mesh particles are drawn in their rest pose: no clips and no skinning.
- vsd backend: only solid, lit, unskinned mesh tracks (no emissive, alpha blend at full alpha) are drawn by vsd-render, with its lighting and shadows, plus mesh tracks with `glass` above 0, which vsd draws as its see-through glass (blurred by `frost` and glowing by their emissive; the arcane burst's crystals are one). Glass that fades or goes below full alpha, double-sided materials (vsd culls back faces) and meshes vsd cannot take are handed to the classic renderer, and the first glass in a scene builds a new vsd renderer. Skinned, emissive, unlit and see-through meshes, and all particles, are drawn by the classic renderer after vsd's frame, in the same colours as the classic backend, hidden behind vsd's solid meshes and ground but not behind its glass: what they draw behind glass shows over it, unblurred. Of those, lit meshes and lit mesh particles that cover what is behind them (alpha, cutout or premultiplied blend, at least half opaque) also cast vsd shadows, through vsd's shadow-pass hook, minus the texels their texture or erosion makes see-through; sprites, rim-shaded particles and unlit or additive draws cast none. Every mesh of the effect is built into vsd's scene up front (hidden until its track plays), so a mesh appearing mid-effect does not rebuild the scene; changing the effect swaps the scene in place with `Renderer::setScene`, a few milliseconds instead of a new renderer.
- classic backend: meshes are drawn with simple lighting and no shadows.
- Mesh textures come from glTF base colour textures only.
- No HDR for effects: over-bright colours are compressed per mesh, and additive particles clip, in both backends. Under vsd they are drawn after its tonemap, in display colours, so they look as in classic.
- gamegui's `Renderer::drawLine` treats its points as separate pairs and reads past the end for more than two points. The editor works around this by drawing polylines one segment at a time.

## License

FX Forge is licensed under either of

- the Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE)), or
- the MIT licence ([LICENSE-MIT](LICENSE-MIT)),

at your option. Unless you state otherwise, any contribution you submit for inclusion in
FX Forge is dual licensed as above, without additional terms.

Fetched dependencies, including gamegui and its DejaVu Sans font, keep their own licenses.
