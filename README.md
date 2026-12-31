# FX Forge

[![CI](https://github.com/bagobor/fxforge/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/bagobor/fxforge/actions/workflows/ci.yml)
[![Web player](https://github.com/bagobor/fxforge/actions/workflows/pages.yml/badge.svg?branch=main)](https://bagobor.github.io/fxforge/)
[![License: MIT OR Apache-2.0](https://img.shields.io/badge/license-MIT%20OR%20Apache--2.0-blue.svg)](#license)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg?logo=cplusplus)
![Vulkan](https://img.shields.io/badge/Vulkan-1.1-AC162C.svg?logo=vulkan)
![Platforms](https://img.shields.io/badge/platforms-Linux%20%7C%20macOS%20%7C%20Windows-lightgrey.svg)

A game effects editor. An effect is a set of tracks on one timeline:

- **Particles**: CPU emitters, described under [Particles](#particles) below.
- **Baked particles**: a particle simulation recorded to a `.fxbake` cache and played back frame by frame.
- **Meshes**: glTF 2.0 models with node animation and skinning, blending two clips, at a speed that can be keyed over time.
- **Sounds**: WAV, MP3 or FLAC files with a volume curve.
- **Events**: named keys with a payload string, reported to the game when playback crosses them.
- **Forces**: attractors, repulsers, vortices and wind that act on the particles of every track.
- **Colliders**: planes, spheres and boxes that particles bounce off.
- **Decals**: a texture projected onto the ground and over meshes, such as a scorch mark or a rune circle, with maps for relief, wetness and glow. See [Decals](#decals) below.
- **Ribbons**: a textured band along the path of the track, of a blade or of each particle of an emitter. See [Ribbons](#ribbons) below.
- **Lights**: point lights and spots that light the ground, the meshes, lit decals and lit particles. See [Lights](#lights) below.

An effect can be split into named **stages**, such as cast, fly and hit. A stage marked to loop repeats until the game asks for the next one (`Player::nextStage()`), and particles carry on across the laps. A loop can **crossfade**: the next lap starts that many seconds before the current one ends, and the two play together while the ending lap's emitters, meshes and sounds fade out and the new lap's fade in. Bursts and events still happen once a lap. The effect's own loop can crossfade the same way, so its particles carry on instead of starting over. A looping sound that spans the whole loop plays straight through the seam instead of restarting each lap.

A game can **drive** tracks along paths it works out itself, such as a projectile's flight (`Player::drive(name, transform)`). The track called that name moves, and so does every track called the name, a space and more: driving "packet" moves "packet core" and "packet trail" too. The keys you set in the editor stay as the preview. A moving emitter spreads its particles along its path between frames, so a fast shot leaves an even trail, and a line emitter driven with an X scale spans two points: a beam.

An effect can have **parameters**, inputs that a game sets while it plays, such as the power of a hit or a team colour (`EffectPlayer::setParameter("power", 0.4f)`). See [Parameters](#parameters) below.

An effect can **glow**: its bright parts shed light over what is next to them on the screen. See [Glow](#glow) below.

Every track has a weight curve, fade in and fade out, and an animated transform. Tracks that draw also have a tint and a blend mode: alpha, additive, premultiplied, multiply, screen, subtract or cutout.

It is written in C++20. Rendering uses Vulkan, and the UI uses [gamegui](https://github.com/bagobor/gamegui) with its Vulkan render device. The 3D viewport goes through a small renderer interface with two backends: [vsd-render](https://github.com/bagobor/vsd-render) (the default: lit, shadowed, tonemapped HDR) and fxforge's own forward renderer (`classic`).

Three programs are built:

- **`fxforge`**, the editor.
- **`fxplay`**, a [standalone player](#player-fxplay): the effect alone, in a window or offscreen, with stills, contact sheets and video.
- **`fxtool`**, a [command-line tool](#effect-files-from-the-command-line-fxtool) that reads, checks and changes effect files with no GPU, and serves the same tools to AI agents as an [MCP server](#mcp-server).

The sample effects also play in a browser: **[bagobor.github.io/fxforge](https://bagobor.github.io/fxforge/)**, and the editor runs there too (see [In the browser](#in-the-browser)).

All three can run with no window and report in JSON, so scripts and AI agents can work on effects and see the result: see [For scripts and AI agents](#for-scripts-and-ai-agents).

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
- **Motion**: lifetime, speed, gravity, drag and turbulence are curves over the track's time. Speed and spin also have curves over each particle's life. A start angle range sets each sprite's angle at birth; 0 to 0 keeps square pixels square.
- **Forces and collisions**: how strongly force tracks push these particles, whether they collide, and their collision radius.
- **Look**: size, colour and erosion over life, and a texture, which is a builtin one or an image file.
  - Mesh: a glTF model drawn for every particle instead of a sprite.
  - Orientation: facing the camera, along the velocity (with stretch), horizontal, or vertical. Mesh particles tumble, point along their velocity (+Y forward), lie flat (the model's +Z side up, its +Y along the ground, heading as a flat sprite does), or stand upright (+Y up). Spin turns flat and upright ones about the emitter's up axis.
- **Material**:
  - Shading is unlit, lit (sprites are lit as balls, meshes by their normals) or rim (bright at the silhouette, like a bubble).
  - Emissive adds glow to lit and rim particles.
  - A texture can be an atlas of tiles, played over the particle's life, picked at random per particle, or looped at a frame rate.
  - The builtin `flames` (churning fire that loops), `tongues` (looping flames drawn to a point, for sprites that follow their motion), `billow` (rolling smoke) and `puffs` textures are 4x4 atlases; `glow` is a soft halo and `scorch` a burn mark.
  - Erosion dissolves a particle from its faint parts, with a soft edge width.

Any value with a ◇ diamond can be keyed. Click its label to edit the curve.

### Dynamic and fluid particles

An emitter's particles are `free` by default: they fly on their own and pass through each other. Two other kinds feel one another. Pick one with `particles are` in the inspector, or add a track with **Track > Dynamic particles** or **Fluid particles**.

- **Dynamic**: solid balls that collide, slide and pile up. Settings: friction, bounce and stickiness.
- **Fluid**: a liquid that pours, splashes, fills a container and levels out, or a gas that rises. Settings: viscosity and surface tension.

![Water pour: a fluid track pours from a spout over a boulder and fills a glass tank](docs/water_pour.png)

![Rockfall: a dynamic track of glowing stones heaps up on a block, spills over its sides and cools](docs/rockfall.png)

![Flame and smoke: fluid tracks rising from a brazier, stirred by a swinging sphere](docs/flame_smoke.png)

Both land on collider tracks and feel force tracks, so give them a floor or a container (a box collider with `keep inside`).

- `particle radius` is the size the solver uses. The drawn size is separate; a sprite about 3 to 4 radii across makes a fluid look closed.
- `draw as liquid` melts a fluid track's particles into one glossy surface that mirrors light and bends what is behind it. New fluid tracks have it on; turn it off for flame, smoke and other gases.
  - `smoothing` runs from separate beads (0) to a glassy sheet (1).
  - The particles' colour tints the liquid, and their alpha sets how clear it is: about 0.3 for water, 1 for paint or lava. The size counts too, at 4 to 5 radii across; texture, shading and blending do not.
  - All liquid tracks of an effect make one surface. The `classic` renderer tints what is behind the liquid and does not bend it.
  - The browser player and editor draw it too. A browser with WebGL 2 but no float render targets shows sprites, and so does the Godot addon.
- `substeps` and `iterations` trade speed for stiffness. Raise the substeps when fast particles pass through thin colliders, the iterations when a pile sinks into itself.
- Match a fluid's rate to its speed and the emitter's size. An emitter that puts out more than fits squirts in every direction.
- For flame or smoke, point a fluid's gravity up (the lift of hot gas) and give it drag (the air around it). Surface tension draws it into tongues, as in the `flame` sample; without it the gas billows, as in `smoke`. Fire looks best with the `tongues` texture on velocity-aligned sprites under screen blending, smoke with lit `puffs`. The solver has no temperature: a particle's colour and size over its life show it cooling.
- A track holds up to 65,536 of them. Dynamic and fluid tracks do not feel other tracks' particles.
- They are simulated in effect space, whatever the emitter's space is, and a loop crossfade does not blend their laps.

The editor and `fxplay` solve them in compute shaders. `fxcore` has the same solver on the CPU, which baking, the Godot export, `fxtool`, the browser player and games use, and which takes over on a device without compute (or with `fxplay --physics cpu`). The two match in how they behave but not particle for particle: rounding differs, and a crowd amplifies it. To keep one exact result, bake the track. The CPU solver suits a few thousand particles.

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

## Decals

A decal track is a box that projects a texture down its own -Y. The picture lies in the box's XZ plane, its top towards -Z, and wraps over whatever solid thing is inside the box. The track's transform places the box (the gizmo moves, turns and scales it; the diamond handles drag its `size`), and its tint, weight, fades and blend mode apply, so an additive decal glows and a multiply one stains.

- `texture`: a builtin or a file. `tiles across` and `tiles down` make it an atlas, and the `tile` curve picks one over the track's time.
- `erosion`: a curve that dissolves the decal from its faint parts.
- `lit`: shade it with the key light instead of showing the texture's own colour.
- `relief map`, `surface map` and `glow map`: see [Surface maps](#surface-maps).
- `on meshes`: off keeps it to the ground.
- `max slope`: surfaces tilted further than this from the box's up are left clean, so a mark does not smear down a wall.

In the editor, `fxplay` and the browser player the receivers are the ground at y = 0 and the effect's solid meshes (full alpha, not cutout). In `fxcore` a decal is a `DecalDraw` in the render list, for the game to project onto its own world.

### Surface maps

Three more pictures, on the same tiles as the texture, give a decal a surface of its own. All are optional.

![Surface decals: molten cracked ground, bullet holes in a wall, a scorch with embers and a puddle with ripples](docs/surface_decals.png)

| Map | Channels | Settings |
|---|---|---|
| `relief map` | rgb: a normal map, +Y to the top of the picture (as in glTF and Godot). a: height, white at the surface. | `relief` sets how steep the slopes are. `depth`, in metres, sinks the picture into the ground, and its high parts then hide and shadow its low ones. |
| `surface map` | r: occlusion, g: roughness, b: metal, as in glTF. a: the parts that erosion takes last. | `roughness` multiplies the map's. Below 0.3 or so a surface looks wet and mirrors the preview's sky and lamps. |
| `glow map` | rgb: light added on top, black for none. | `glow` is a curve over the track's time, so cracks can pulse and embers cool. |

Relief shading and the surface map need `lit`; depth and glow work without it. `fxtool validate` warns about a map that has no effect. The mirrored lamps are the preview's own, and a decal mirrors no other tracks. A decal with depth costs more, as each pixel looks along the view ray for the point it lands on.

The `surface_decals` sample uses all of them. `tools/decal_maps.py` draws its textures, and shows how to pack the channels.

## Ribbons

![Charged strike: wisps wind in to a core of light, then burst; sword dance: a blade leaves a sweep and throws sparks](docs/ribbons_lights.png)

A ribbon shows the last `trail seconds` of a path as a band, and it follows one of three things:

- the track's own position, when `follows particles` is empty and `facing` is `camera`;
- a blade, with `facing` set to `blade`: the band lies along the track's own X axis, `width` metres across, so keys that turn the track sweep out the surface that the blade cut;
- every particle of a track, named in `follows particles`: sparks and shards then each draw a trail. The particles must be free ones, not a dynamic or fluid simulation.

| Property | What it does |
|---|---|
| `texture` | Its width runs along the trail and its height across. `streak` and `strands` are the builtins made for ribbons. |
| `width over trail`, `color over trail`, `erosion over trail` | Curves from the head (0) to the end (1). By default the width tapers to nothing. |
| `texture fit`, `repeats`, `scroll` | Stretch the texture over the whole trail or repeat it each metre, and move it towards the end. |

The path comes from the track's keys, so a seek shows the same ribbon as playing to that time. A track that the game drives leaves its ribbon along the driven path.

## Lights

A light track lights what is around it while its clip plays. The track's tint is the colour, and its weight and fades scale the brightness.

- `kind`: `point` shines all around. `spot` shines along the track's -Y, `cone angle` degrees from the middle to the edge.
- `intensity` and `range` are curves. Intensity is the brightness close to the lamp. A surface one metre away gets half of it.
- `flicker` and `flicker speed`: the same flicker each time the effect plays.

Up to 16 lights act at once, the brightest ones when there are more. They cast no shadows. In `fxcore` a light is a `LightDraw` in the render list, for the game to hand to its own renderer.

The `sword_dance` and `charged_strike` samples use both kinds of track.

## Glow

With glow on, FX Forge draws an effect in HDR colour, where stacked sparks and flames get brighter than white. The light above a threshold is blurred and added to the picture. In the editor, press **Effect settings** and set the values under **Glow**:

| Property | What it does |
|---|---|
| `strength` | How much of the blurred light is added. 0, the default, turns glow off: the effect is then drawn as before, with colours cut off at white. |
| `threshold` | The brightness from which a part glows. 1 is the screen's white. |
| `radius` | How far the light spreads, from 0 to 1. |

A track's colours, and its `emissive`, may go above 1. Those parts glow the more.

The editor, `fxplay` and the browser player all draw it, and `fxtool cost` lists its share of the GPU time as `glowGpuMs`. In a browser with WebGL 2, glow needs float render targets (`EXT_color_buffer_float`). Without them the page draws the effect with no glow and says so in the console.

Six samples glow: `arcane_burst`, `charged_strike`, `fire_fountain`, `fireball`, `flame` and `sword_dance`.

## Parameters

A parameter is a number or a colour with a name. Its **links** say which properties of which tracks it acts on.

- A number has a `min` and a `max`. Each link turns its place between them into a factor, `at min` to `at max`, that multiplies the property, replaces it or adds to it. The property's own curve keeps its shape.
- A colour replaces a tint, or multiplies it.

In the editor, press **Effect settings**, then **Add parameter**. To link a property, right-click its name in the inspector and pick the parameter. A dot marks a linked property.

A game sets them by name while the effect plays. Particles that are already in the air stay where they are:

```cpp
player.setParameter("power", 0.4f);
player.setParameter("team", glm::vec3(1.f, 0.25f, 0.1f));
```

`fxplay` sets them for a still or a video:

```bash
./build/fxplay samples/effects/charged_strike.fxeffect --headless --sheet strike.png --set power=0.2 --set team=1,0.25,0.1
```

The browser player shows a slider or a colour box for each one. In Godot a game sets those that change how a track looks or sounds (see [Effects in Godot](#effects-in-godot)).

## Build

You need CMake 3.24 or newer, Ninja, a C++20 compiler and the Vulkan SDK (on macOS, MoltenVK). All other dependencies are fetched by CMake: gamegui, slang-effects (which fetches the Slang compiler; its `sfxc` cooks the shaders), vsd-render, GLFW, nativefiledialog-extended, glm, nlohmann/json, cgltf, stb, miniaudio and doctest. On Linux the file dialogs also need the D-Bus headers (`libdbus-1-dev` on Debian and Ubuntu).

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
```

```bash
ninja -C build
```

```bash
ctest --test-dir build --output-on-failure
```

`-DFXFORGE_BUILD_EDITOR=OFF` builds only the runtime library `fxcore`, `fxtool` and the tests, with no GPU or UI. `-DFXFORGE_RENDER_TESTS=ON` adds tests that draw offscreen with `fxplay`, `fxforge` and `fxtool`; they need a Vulkan device (a software one such as lavapipe will do), and the one that drives two editors needs Python 3. `-DFXFORGE_HOT_RELOAD=OFF` leaves out [shader hot reload](#shader-hot-reload), so the editor does not link the Slang compiler (for a release build); with the render tests on, a hot reload build also tests an edit and a broken edit of the shaders. `-DFXFORGE_VSD=OFF` leaves out vsd-render; the viewport then uses the classic renderer. To build against a local vsd-render checkout, add `-DFETCHCONTENT_SOURCE_DIR_VSD_RENDER=<path>`.

## Run

```bash
./build/fxforge samples/effects/fire_fountain.fxeffect
```

### Panels

- **Toolbar**: icon buttons for New, Open, Save, Save as, Undo/Redo, Play/Pause, Stop, Next stage, Track (add one), Duplicate, Delete, Bake, Unbake and Godot (export the effect for Godot). Buttons that can't run now are dimmed.
- **Files**: Open, Save as, the Godot export and the `Browse...` line of the inspector's file menus use the system's own file dialog. Save writes an effect back to its file and asks where only when it has none yet; Save as asks each time and suggests a file name made from the effect's name. Saved into another folder, an effect keeps its textures, models and sounds: their names are rewritten to lead there from the new folder.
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
  - E enables or disables a track. S shows it alone. This solo is for looking: the effect does not change and the file does not keep it. The inspector's `solo` field is the saved one, and a track that has it shows an outlined S.
  - Cmd-click track names to select several. **Groups**, in the stage strip's header, makes a group of them, shows a group alone and clears the solo. It also adds the selected tracks to a group, takes them out and deletes a group, each as one undo step. Groups are saved in the effect.
  - Drag event markers to move them, and double-click an event track to add one.
  - Alt-drag pans and the wheel zooms.
  - Right-click a track for duplicate, delete, move, bake and unbake.
- **Inspector**:
  - Drag a number to scrub it, or click it to type. Alt+wheel steps a value.
  - A field you click starts with its whole value selected, so typing replaces it. The arrows, Home and End move the caret, with Ctrl or Alt a word at a time, and Shift selects. Click to place the caret, drag to select, double-click to select everything. Cut, copy, paste and select all have their usual keys. Enter keeps the value and Esc drops it.
  - A choice (blend, shape, shading) is a drop-down list: click the field and pick from the list under it. A file field has the same list behind its chevron, with the files beside the effect and `Browse...`. A list too long for the window scrolls: wheel, arrows, Home and End.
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
| Shift+Cmd+S | Save as |
| Cmd+O | Open |
| Cmd+N | New |
| Cmd+D | Duplicate |
| Cmd+B | Bake |
| Cmd+E | Export for Godot |
| Delete | Remove the selected key, else the selected event, else the selected stage, else the selected track |
| W / E / R | Gizmo: move / rotate / scale |
| X | Gizmo: world / local axes |
| Cmd while dragging | Gizmo: flip snapping for this drag |
| 1 / 3 / 7 | View from the front / right / top (shift: back / left / bottom) |

### Baking

Select a particle track and press **Bake**. This writes `<effect>_<track>.fxbake` next to the saved effect and turns the track into a baked track. **Unbake** turns it back into the emitter it came from.

### Shader hot reload

The editor's shaders are in `src/render/shaders/fx.slang`. In a build with `FXFORGE_HOT_RELOAD` (on by default) the editor cooks that file itself when it starts, then again each time it or a module it imports is saved. A good cook swaps in new pipelines on the next frame. A failed one keeps the old pipelines drawing and lists the compiler's errors at the bottom of the viewport until a save compiles. Changes that would need new descriptor sets (a binding added, dropped or read in another stage, or a different push block) are refused with a message: restart the editor for those.

`--shader-dir DIR` reloads from another folder's `fx.slang`, for example a copy to experiment on. Timed runs (`--frames`, `--screenshot`, `--headless`, ...) use the shaders built into the binary unless `--shader-dir` is given. With it they start from that `fx.slang` and then take changes only at `reload` steps of `--input`, so a capture is the same however fast the cooks are; the same goes for any run while its `--input` steps last.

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
| `--cmd NAME` | Run an editor command after loading, e.g. `bake`, `save`, `gizmo-rotate`, `gizmo-scale`, `gizmo-space`, `gizmo-snap`, or `view-front` (also `back`, `left`, `right`, `top`, `bottom`). `"NAME ARGUMENT"` gives the command one argument: `"open FILE"`, `"save-as FILE"`, `"export-godot FOLDER"`, `"solo ID"`, `"solo-group NAME"`, `"mark ID"`, and `"group-add NAME"`, `"group-remove NAME"` (the selected tracks), `"delete-group NAME"`. Repeatable. |
| `--frames N` | Quit after N frames |
| `--screenshot F.png` | Save the last frame |
| `--mute` | No audio |
| `--listen`, `--no-listen` | Whether `fxtool` may talk to this window (see [Working in an open editor](#working-in-an-open-editor)). On in a window that stays open, off in timed and headless runs. |
| `--no-dialogs` | The editor's own menus in place of the system's file dialogs. Timed and headless runs never show a dialog: Open and the Godot export show a menu there, and `save-as` needs its file. |
| `--width W --height H` | Window size |
| `--camera "X Y Z D YAW PITCH"` | Look at X Y Z from D units away, at a yaw and pitch in degrees, instead of framing the effect |
| `--renderer NAME` | Viewport backend: `vsd` (the default) or `classic`. If vsd-render cannot start, the editor says so and uses `classic`. |
| `--validation` | Turn on the Vulkan validation layers. With Homebrew, also set `DYLD_LIBRARY_PATH=/opt/homebrew/lib`. |
| `--shader-dir DIR` | Reload the shaders from `DIR/fx.slang` when it changes (see [Shader hot reload](#shader-hot-reload)) |
| `--input "steps"` | Scripted mouse and keys, separated by `;`: `click X Y [B] [mods]`, `dbl X Y`, `move X Y`, `down B`, `up B`, `scroll D`, `key NAME [shift cmd alt]`, `keydown NAME`, `keyrepeat NAME` and `keyup NAME` (a key held across steps, and the system's repeat of it), `type TEXT`, `wait N`, `shot F.png`. Also `copy FROM TO` (rewrites a file, say a shader) and `reload [SECONDS]` (waits for the next shader cook and takes it). Coordinates are in window units. |
| `--seconds S` | Quit after S seconds of frames |
| `--headless` | No window: the editor draws to an offscreen image and needs no display. A timed run, unless `--listen` is given with no `--frames`: then it stays up until it is killed, or exits with 1 at once if it cannot listen. |
| `--scale F` | Headless: pixels per window unit (2 gives a retina-sized picture) |
| `--record OUT` | A video of the timed run, every frame of it: `OUT.mov` (written by fxforge itself, with sound), `.mp4` / `.webm` / `.gif` (through `ffmpeg`, if installed), a folder or `f_%04d.png` (PNG frames). Needs `--frames`, `--seconds` or `--input` to say how long. |
| `--fps N` | Frame rate of the video (default 30) |
| `--list-commands` | Print the editor commands `--cmd` takes |
| `--version`, `--help` | |

The environment variable `FXFORGE_NO_MULTIVIEW=1` (or `true`, `yes`, `on`) leaves Vulkan multiview off, to test the shaders and shadows of devices without it.

Timed runs (`--frames`, `--seconds`, `--screenshot`, `--record`, and `--headless` without `--listen`) step at a fixed rate: 1/60 s, or the video's frame time when recording. They don't take the keyboard focus and they ignore real input.

```bash
./build/fxforge samples/effects/fireball.fxeffect --headless --play --seconds 5 --record editor.mov
```

## Player: fxplay

`fxplay` shows an effect with no editor around it. With no output option it opens a window and plays: drag to orbit, right-drag to pan, wheel to zoom, Space to pause, R to restart, N for the next stage, Left/Right to step, F to frame the effect, G for the grid. `--watch` reloads the effect whenever its file changes, so it can sit next to whatever is editing the file.

```bash
./build/fxplay samples/effects/fireball.fxeffect --watch
```

With an output option it draws what was asked and quits. `--headless` draws offscreen instead of in a window; it needs a Vulkan device but no display.

```bash
./build/fxplay samples/effects/fireball.fxeffect --headless --sheet sheet.png --count 8 --columns 4
```

![A contact sheet of the fireball: eight frames with their times](docs/fireball_sheet.png)

| Option | What it does |
|---|---|
| `--screenshot F.png` | A still at `--time T` (default: the middle of the effect) |
| `--sheet F.png` | A contact sheet: several frames in one picture, each with its time. `--times "0,0.5,1"` picks them, or `--count N` spreads N evenly (default 8) over `--from T --duration S`; `--columns N` sets the row length. |
| `--record OUT` | A video at a fixed frame rate (`--fps N`, default 30) over `--from T --duration S` (default: the whole effect). `OUT.mov` is Motion-JPEG with PCM sound, written with no other program; `.mp4`, `.webm`, `.mkv` and `.gif` are converted by `ffmpeg` when it is on the PATH; a folder or `f_%04d.png` gives PNG frames. Looping stages play one lap each unless `--hold-stages` is given; `--stage N` starts at a stage. |
| `--cost` | Play it at `--fps N` (default 60) over `--from T --duration S` and measure each frame: GPU and CPU time, particles, draw calls, triangles, fill and overdraw, texture and model memory, and each track's share. The numbers are in the `--json` report; `fxtool cost` prints them as a table. |
| `--stills DIR` | Each time of `--times` as a PNG in a folder |
| `--assets DIR` | Look for textures, models and sounds here instead of beside the effect |
| `--frames N` | Just draw N frames (a smoke test) |
| `--headless` | Draw offscreen, with no window |
| `--width W --height H` | Size in pixels (default 1280x720; a sheet's frames default to 480x270) |
| `--camera "X Y Z D YAW PITCH"` | A fixed view. Without it the camera frames the whole effect over its length; `--yaw A`, `--pitch A` and `--zoom F` adjust that framing. |
| `--set NAME=VALUE` | Set a [parameter](#parameters): a number, or a colour as `R,G,B` from 0 to 1. Repeat it for more. |
| `--physics cpu\|gpu` | Where dynamic and fluid particles are solved (default: the GPU, if it can) |
| `--no-grid`, `--renderer NAME`, `--loop`, `--once`, `--mute`, `--validation` | As they read |
| `--json` | Print one JSON object describing the run: the files written, the camera used, particle counts, events fired and problems |

## In the browser

`web/` builds a player for the browser with Emscripten: `fxcore` plays the effect and draws it with WebGPU, or with WebGL 2 where the browser has no WebGPU (Firefox and Chrome on Linux, for now; `?renderer=webgl` forces it). It plays the sample effects, packed into the page: pick one from the list, or open the page with `?effect=gravity_well`. Drag to orbit, right-drag to pan, scroll to zoom; Space pauses, R restarts, N goes to the next stage, F frames the effect, G hides the grid and M turns on the sound (browsers allow sound only after a click). The time bar scrubs.

**Open in editor** opens the effect in the editor, which also runs in the page (`editor.html`, or `editor.html?effect=NAME`). It is the native editor built for the browser: the same toolbar, timeline, curves and inspector, drawn by gamegui over the same WebGPU or WebGL 2 renderer. Open lists the samples, and a `.fxeffect` file dropped on the page opens too (its models, textures and sounds are looked up among the samples). Save writes into the page and downloads the file, because the page's files are gone when the tab closes; closing or reloading the tab with unsaved edits asks first. Godot export, baking to disk, shader hot reload and the `fxtool` editor link do not work in the browser.

On a phone, or in any window narrower than 720 pixels, the editor stacks its panels: the viewport on top, the tracks under it, and Inspector and Curves sharing the bottom behind two tabs. A tap on an animated property's name opens its curve, and a drag up or down scrolls the inspector, since a touch screen has no wheel. Where the labelled toolbar doesn't fit, its buttons show icons only.

Every push to `main` rebuilds it and publishes it to GitHub Pages (`.github/workflows/pages.yml`). To build it yourself you need Emscripten 7 (`emcmake` on the PATH), Ninja and Rust 1.87 or newer (`cargo`):

```bash
./web/build.sh
```

The first run also builds `sfxc`, the shader cooker, for this machine and downloads the Slang SDK it needs, and `tools/wgsl2glsl`, which makes the WebGL 2 shaders. With a native build at hand, use its `sfxc` instead:

```bash
FXWEB_CMAKE_ARGS="-DSFXC_EXE=$PWD/build/_deps/slang_effects-build/sfxc" ./web/build.sh
```

The player and the editor are then in `build/web/site`. Serve that folder over `http://localhost` (WebGPU needs a secure context, which plain http on another address is not):

```bash
python3 -m http.server 8750 --directory build/web/site
```

The renderer in `web/src` is ported from [Cyber Rangers](https://github.com/bagobor/cyber-rangers), a game built on FX Forge: a planner (`scene_plan.cpp`) decides what to draw, and the WebGPU and WebGL 2 backends draw it over the same dark ground as the native player. Both use the native shaders, cooked from Slang to WGSL, plus vsd-render's lighting without its shadows (`fx_web.slang`); for WebGL 2, `tools/wgsl2glsl` turns that WGSL into GLSL. The player solves dynamic and fluid particles on the CPU. A laptop keeps 60 frames per second with the full tank of the water pour. The build uses WebAssembly SIMD, which Safari has since 16.4. The editor's gamegui devices come from Cyber Rangers as well (`gui_device.cpp`, `gui_device_gl.cpp`); `editor_app.cpp` builds for the browser with `FXFORGE_NO_VULKAN`.

## Effect files from the command line: fxtool

`fxtool` works on `.fxeffect` files directly. It needs no GPU and no display, and is built even with `-DFXFORGE_BUILD_EDITOR=OFF`.

```bash
./build/fxtool info samples/effects/fireball.fxeffect
```

```bash
./build/fxtool props samples/effects/fireball.fxeffect "orb fire" color
```

```bash
./build/fxtool set my.fxeffect "orb fire" emitter.rate 80 emitter.texture flames
```

| Command | What it does |
|---|---|
| `info FILE` | The effect at a glance: stages, tracks, problems |
| `props FILE [TRACK] [MATCH]` | The properties of a track (or of the effect) with their values, ranges and options |
| `get FILE TRACK ID` | One property's value |
| `set FILE TRACK ID VALUE [ID VALUE]...` | Set properties and save. All of them apply or none. |
| `add FILE TYPE [NAME]`, `remove FILE TRACK`, `duplicate FILE TRACK [NAME]` | Add, delete or copy a track |
| `new FILE [NAME]` | A new, empty effect |
| `bake FILE TRACK` | Bake a particle track into a cache |
| `export-godot FILE DIR [FPS]` | Bake the whole effect for Godot (see [Effects in Godot](#effects-in-godot)) |
| `validate FILE...` | Missing files, tracks that never play, events that cannot fire... Exit code 1 when there are errors. |
| `simulate FILE` | Play it once with no renderer: particle counts over time, the peak, events fired |
| `schema` | Every track type and property there is, as JSON |
| `frame FILE OUT.png [TIME]`, `sheet FILE OUT.png [COUNT]`, `video FILE OUT.mov` | Draw through `fxplay --headless` |
| `compare A B OUT.png [TIME]...` | Two effects, or an effect and a picture, one above the other with their difference (see [Comparing and measuring](#comparing-and-measuring)) |
| `variants FILE OUT.png TRACK ID VALUE...` | The effect once for each value of one property, in one labelled picture |
| `cost FILE [METRIC LIMIT]...` | What the effect takes to play. Exit code 1 when a metric is over its limit. |
| `tools`, `call TOOL 'JSON'` | List the tools; run any of them with JSON arguments |
| `mcp` | Serve the tools over MCP |

A TRACK is its index (from 0), `#id` or its name; `effect` (or `-`) means the effect's own properties. A VALUE is JSON, or plain text for strings:

| Kind | Value |
|---|---|
| float, int, uint | `12.5` |
| bool | `true` |
| text, enum | `flames`, `additive` |
| vec3 | `[1,0.5,0]` |
| curve | a constant (`40`, `[0,-2,0]`, `[1,0.6,0.2,1]`) or `{"keys":[[0,1],[0.5,0.2,"smooth"],[1,0]]}`: time, value and optionally `step`, `linear` or `smooth` |

Values are clamped to the property's range. `-o OUT` writes a copy instead of changing the file; `--json` makes every command print JSON.

### Comparing and measuring

These three run `fxplay --headless`, so they need a Vulkan device. They leave the effect's file as it is.

```bash
./build/fxtool compare before.fxeffect after.fxeffect diff.png 0.5 1 2
```

`compare` draws both effects from one camera at the same times and prints how far apart they are. `changedPercent` is the share of pixels that differ, `rms` the size of the difference (0 to 255), and `blurredRms` the same after blurring both, which stays small when sparks land elsewhere but the light and shapes agree. `edits` lists the properties that differ. Either side can be a PNG or JPEG, such as a reference to match. Keep the older version in the same folder as the new one: models, textures and sounds are looked up from the effect's folder, and one that is missing shows as a difference (`problems` names it).

```bash
./build/fxtool variants samples/effects/fireball.fxeffect rates.png fireball emitter.rate 20 80 400
```

`variants` takes its picture in the middle of the track you vary. The MCP tool `render_variants` also takes several times, and variants that change more than one property.

```bash
./build/fxtool cost samples/effects/rockfall.fxeffect particles 1000 gpuRelative 6
```

`cost` plays the effect at 60 frames a second and prints the mean, the 95th percentile and the largest of each metric:

| Metric | What it is | A limit holds |
|---|---|---|
| `gpuMs` | GPU milliseconds the effect adds to a frame, without the scene around it | the 95th percentile |
| `gpuRelative` | `gpuMs` divided by the time of the empty scene | the 95th percentile |
| `cpuMs` | CPU milliseconds to advance the effect and record its frame | the 95th percentile |
| `particles`, `drawCalls`, `triangles` | Counts in a frame | the largest |
| `fill` | The area the sprites cover: 1 is the whole picture once | the largest |
| `overdraw` | The most sprites over each other at one spot | the largest |
| `textureMB`, `modelMB` | Memory of the files it uses, textures uncompressed | the number |

Times belong to the machine they were measured on. A GPU also changes its clock with its load, so `gpuMs` differed up to threefold between runs of one sample on an M5, and `gpuRelative` by less than a third: compare versions with that one. Counts, `fill` and `overdraw` are the same on every machine, so put those in a budget that CI checks. `fill` leaves out dynamic and fluid sprites, which exist only on the GPU; `fillLeavesOut` names their tracks.

### MCP server

`fxtool mcp` is a [Model Context Protocol](https://modelcontextprotocol.io) server on stdin and stdout, so an AI agent can work on effects as tools: `list_effects`, `describe_effect`, `get_properties`, `set_properties`, `edit_tracks`, `edit_stages`, `edit_events`, `edit_parameters`, `create_effect`, `validate_effect`, `simulate_effect`, `bake_track`, `export_godot`, `get_schema`, `render_frame`, `render_sheet`, `render_video`, `compare_effects`, `render_variants` and `effect_cost`. `render_frame`, `render_sheet`, `compare_effects` and `render_variants` return the picture to the model, so it sees what it made; they run `fxplay --headless`, which is looked for next to `fxtool`, on the PATH, or where `FXFORGE_PLAYER` says.

The repository's `.mcp.json` registers it for Claude Code started in this folder (after a build). Anywhere else:

```bash
claude mcp add fxforge -- /path/to/fxforge/build/fxtool mcp
```

For other clients the server is the command `/path/to/fxforge/build/fxtool` with the argument `mcp`.

### Working in an open editor

An editor window that stays open takes requests from `fxtool` on the same machine, so an agent can work on what you are looking at. The window's title ends in its session id, such as `[3fa9c1]`.

| Tool | What it does |
|---|---|
| `editor_sessions` | The open windows: session, document, effect, file, unsaved changes, revision |
| `editor_state` | Tracks, groups, selection, view solo, time, camera, revision |
| `editor_view` | Seek, play or pause, select, solo tracks or a group, move the camera. The effect and its file stay as they are |
| `editor_capture` | A picture of the 3D view, without the overlay |
| `editor_apply` | Edit properties, tracks (add, duplicate, remove, move), stages, events, parameters and groups, as one step of the window's undo history |
| `editor_action` | Undo, redo or save |

One `editor_apply` can add a track and set it up: the op that adds it gives it a name with `as`, later ops of the call use that name as their `trackId`, and the answer lists the new ids under `added`.

`editor_apply` takes the revision you read. If the effect changed since, it changes nothing and the error carries the new revision. A window refuses changes while you drag in it, type in a field or have a list open. If you switch to another program and leave a field or a list open, the next change from a client closes it first and keeps what you typed. Only `editor_action` with `save` writes the file. The file tools still work on an open effect, but they change the file alone: their result then names the window, whose next save would overwrite the change.

Each window listens on a local socket in a folder only your user can open: `/tmp/fxforge-<uid>`, or `%LOCALAPPDATA%\fxforge\run` on Windows. `FXFORGE_RUNTIME_DIR` moves it; set it for both programs. Nothing listens on the network, and any program running as you can connect. `--no-listen` turns it off.

## Effects in Godot

`fxtool export-godot` plays an effect once, offline, and writes what it saw: Godot then replays the recording. Nothing is simulated in the game, so an effect costs one draw call per particle track and looks the same on every run.

```bash
./build/fxtool export-godot samples/effects/fireball.fxeffect /path/to/project/effects
```

That writes `fireball.fxbaked` plus the textures, models and sounds it uses into the folder. The editor does the same from its Godot button (Cmd+E), with the effect as it stands on screen, unsaved edits included: it asks for the folder in the system's dialog, starting where the last export went or in the `effects` folder of a Godot project near the effect. Choose a Godot project's own folder and the files go to its `effects` folder. Copy [`godot/addons/fxforge`](godot/addons/fxforge) into the project's `addons`, enable the plugin "FX Forge" in Project Settings, and Godot imports the `.fxbaked` file as a resource. Then:

```gdscript
var fx := FxEffect.new()
fx.effect = preload("res://effects/fireball.fxbaked")
fx.event.connect(func(name, payload, time): print(name, " ", payload))
add_child(fx)        # plays at once; fx.autoplay = false to wait for play()
...
fx.next_stage()      # leave a looping stage, as FX Forge's own player does
```

A game that gets its bundles without Godot's editor (a project never opened there, a download) reads one with `FxBakedEffect.load_file(path)`: see the [addon's README](godot/addons/fxforge/README.md#loading-without-the-editors-import).

| In the effect | In the bundle | In Godot |
|---|---|---|
| Particle tracks, baked caches | A float texture per track: one column per particle, four texels per frame (position and size, colour, velocity and rotation, tile and erosion) | One `MultiMesh` and one shader per track; the shader blends two frames |
| Mesh particles | The same texture, with a rotation instead of a velocity | The model's meshes, instanced |
| Mesh tracks | The model with its clips (and the blend between two) baked into one animation; the track's transform and tint per frame | The model's scene, an `AnimationPlayer` held at the right time |
| Ribbon tracks | A float texture per track: per frame, the points of each path with their age, colour and width | One mesh and one shader per track |
| Light tracks | Position, direction, range and colour per frame | An `OmniLight3D` or `SpotLight3D` that lights the scene, and the same light on the effect's own lit tracks |
| Parameters | The tracks they act on, and by how much | `set_parameter(name, value)` |
| Sounds | The file, and its volume per frame | `AudioStreamPlayer3D` |
| Events | Name, payload and time | The `event` signal |
| Stages, loops, crossfades | Their times; for each loop, its first laps and one lap that repeats | `FxEffect` keeps time as FX Forge's player does: `stage_changed`, `next_stage()`, `finished` |

A loop is recorded from the real player going round it, so particles that outlive a lap, and the hand-over of a crossfade, are in the recording: the lap repeats with no seam.

The demo project in [`godot`](godot) plays the five samples:

```bash
ninja -C build fxtool
```

```bash
godot/export_samples.sh
```

Then open `godot/project.godot`. [`godot/addons/fxforge/README.md`](godot/addons/fxforge/README.md) lists the node's properties and the bundle's format.

Limits of the Godot export:

- Sizes: 30 frames a second in half floats by default. The fireball (31 tracks, 5.2 s) is 6.4 MB, the fire fountain 0.4 MB. `FPS` trades size for smoothness between frames.
- A baked loop repeats one lap. In FX Forge every lap draws new random numbers.
- Colours: FX Forge blends display colours and Godot blends light. Solid and alpha-blended tracks match; stacked additive glows come out dimmer, and see-through alpha layers a little more solid. `FxEffect.glow_gamma` moves the additive tracks between the two.
- Lit tracks use FX Forge's own simple lighting (`FxEffect.light_direction`), not the scene's lights, and cast no shadows. Glass is see-through with no refraction, as in the classic backend.
- Screen blend is approximated (Godot has no such blend mode). Alpha sprites are not sorted back to front within a track.
- Forces and colliders need no export: their work is in the recorded particles.
- Decals become Godot `Decal` nodes, so they land on the game's own geometry, lit by the scene. Additive and screen decals are exported as emission; multiply, subtract, premultiplied and cutout become alpha, and erosion is left out (the export warns about both). The relief map becomes the decal's normal texture, the surface map its ORM texture and the glow map its emission, with `glow` as the energy; `depth` is left out, with a warning, and additive and screen decals take no maps. Unlit decals are lit by the scene like the rest, `on meshes` has no effect, and the effect's own meshes receive nothing (their shader is unshaded). `max slope` is soft in Godot: the decal fades with the tilt and is gone at a wall unless the limit is 90. Decals need the Forward+ or Mobile renderer (Compatibility draws none), and `FxEffect.glow_gamma` does not change them.
- Parameters act on what a track shows: tint, scale, size, emissive, ribbon width, light intensity and range, volume. One that acts on the simulation, such as the number of sparks, is baked at its value in the file, and the export says which.
- A ribbon that follows a track the game drives shows its recorded path.
- Godot's own falloff shapes the lights on the scene. The addon picks the closest curve it offers, so they come near FX Forge's and do not equal them. `FxEffect.light_energy` sets their strength, and 0 turns them off.
- Glow is left out, with a warning. In Godot it belongs to the scene: turn it on in the `Environment`.
- Tested with Godot 4.7.1 on macOS (Forward+, Mobile and Compatibility).

## For scripts and AI agents

- **No display needed.** `fxtool` needs nothing; `fxplay --headless` and `fxforge --headless` draw offscreen and need only a Vulkan device (lavapipe will do).
- **Seeing an effect.** `fxplay --sheet` puts the effect's whole life in one picture; `--screenshot` is one moment; `--record` is for people.
- **Reading and changing an effect.** `fxtool`, or the same tools over MCP. Property ids are stable, values are checked and clamped, and errors say what would have worked.
- **Judging a change.** `fxtool compare` shows two versions, or a version and a reference picture, with numbers; `fxtool variants` tries several values at once; `fxtool cost` holds an effect to a budget.
- **Checking.** `fxtool validate` and `fxtool simulate` need no GPU. Runs are deterministic: fixed time steps and seeded particles.
- **Machine-readable.** `--json` on `fxplay` and `fxtool`; exit codes are 0 done, 1 failed, 2 bad arguments.
- **Driving the editor itself.** `--cmd`, `--input`, `--screenshot` and `--record`, with `--list-commands` for the command names. For an editor that keeps running, the [`editor_*` tools](#working-in-an-open-editor).

[AGENTS.md](AGENTS.md) has the short version for agents working in this repository.

## Layout

| Path | Contents |
|---|---|
| `src/core` | `fxcore`, the runtime with no GPU dependency: effect model and JSON, curves, particle simulation, baking, glTF loading and skinning, player, audio, property reflection, effects as data for tools (`inspect.h`), the Godot export (`godot_export.h`), PNG, contact sheet and video writing (`video.h`), picture comparison (`picture.h`), what a frame costs (`cost.h`) |
| `src/render` | `fxrender`: Vulkan context, the viewport renderer interface (`viewport_renderer.h`), the vsd-render backend, the classic 3D renderer (meshes, particles, lines), and in `shaders/` its Slang shaders (`fx.slang`, the vsd backend's `blit.slang`, the particle solver's `sim.slang`, which `gpu_particles.h` runs, the liquid surface's `fluid.slang`, which `fluid_surface.h` runs, and `glow.slang`, which `glow_view.h` runs) |
| `src/editor` | `fxforge`, the app: gamegui host, timeline, curve editor, inspector, viewport |
| `src/player` | `fxplay`, the standalone player |
| `web` | `fxweb` and `fxedit`, the player and the editor for the browser: their pages, build script and WebGPU / WebGL 2 renderer |
| `src/tool` | `fxtool`: the tools (`tools.cpp`), those that compare and measure (`study_tools.cpp`), those for an open editor (`live_tools.cpp`), the MCP server (`mcp.cpp`) and the command line |
| `tools` | Python scripts that make the samples and pictures, and `wgsl2glsl` (Rust), which the browser build turns its shaders into GLSL with |
| `data` | The editor's gamegui layout, menu script, style sheet and fonts. gamegui's own skin is used from its source tree. |
| `samples` | Twelve effects with their models, textures, sounds and baked cache. `tools/gen_samples.py` regenerates them. |
| `godot` | The Godot addon (`addons/fxforge`) that plays what `fxtool export-godot` writes, and a demo project |
| `tests` | doctest unit tests for `fxcore` and the live session's requests, an MCP session test, offscreen drawing and editor tests |
| `docs/DESIGN.md` | Design notes |

## Known limits

- Tested on macOS (Apple silicon, MoltenVK) only.
- The browser player and editor do not draw shadows. The player plays only the samples packed into the page; the editor opens those and dropped files, and saves by downloading.
- Video: the built-in `.mov` is Motion-JPEG, so files are large (about 1 MB a second at 960x540); other formats need `ffmpeg`. Sound is recorded only in `.mov` and the formats made from it.
- The `editor_*` tools take times in seconds, not frame numbers. A window with a system file dialog open does not answer until the dialog closes.
- `fxtool cost` has run on Apple silicon only. Where a Vulkan device has no timestamps it reports the time from submit to finish instead, and says so in `gpuClock`.
- Free particles are simulated on the CPU, dynamic and fluid ones on the GPU in the editor and `fxplay`. A seek re-simulates from the start of the track.
- Particles do not collide with mesh tracks, only with collider tracks, and only dynamic and fluid ones collide with each other, within their own track.
- The liquid surface is a screen effect: it casts no shadow, and it bends only what was drawn before it.
- Alpha and premultiplied particles are sorted back to front within a track, not between tracks. Tracks draw in timeline order. Cutout particles, and alpha mesh particles, write depth instead.
- Mesh particles are drawn in their rest pose: no clips and no skinning.
- vsd backend: only solid, lit, unskinned mesh tracks (no emissive, alpha blend at full alpha) are drawn by vsd-render, with its lighting and shadows, plus mesh tracks with `glass` above 0, which vsd draws as its see-through glass (blurred by `frost` and glowing by their emissive; the arcane burst's crystals are one). Glass that fades or goes below full alpha, double-sided materials (vsd culls back faces) and meshes vsd cannot take are handed to the classic renderer, and the first glass in a scene builds a new vsd renderer. Skinned, emissive, unlit and see-through meshes, and all particles, are drawn by the classic renderer after vsd's frame, in the same colours as the classic backend, hidden behind vsd's solid meshes and ground but not behind its glass: what they draw behind glass shows over it, unblurred. Decals are the exception: glass keeps them off, so a decal behind it does not show at all. Of those, lit meshes and lit mesh particles that cover what is behind them (alpha, cutout or premultiplied blend, at least half opaque) also cast vsd shadows, through vsd's shadow-pass hook, minus the texels their texture or erosion makes see-through; sprites, rim-shaded particles and unlit or additive draws cast none. Every mesh of the effect is built into vsd's scene up front (hidden until its track plays), so a mesh appearing mid-effect does not rebuild the scene; changing the effect swaps the scene in place with `Renderer::setScene`, a few milliseconds instead of a new renderer.
- Light tracks cast no shadows. They do not light glass drawn by vsd, or the liquid surface.
- classic backend: meshes are drawn with simple lighting and no shadows.
- Mesh textures come from glTF base colour textures only.
- Without [glow](#glow), over-bright colours are compressed per mesh and additive particles clip, in both backends. Under vsd they are drawn after its tonemap, in display colours, so they look as in classic. Glow comes from the effect's own draws: what vsd-render draws is cut off at white before it, so vsd's meshes and glass add to it up to white and no further.
- gamegui's `Renderer::drawLine` treats its points as separate pairs and reads past the end for more than two points. The editor works around this by drawing polylines one segment at a time.

## License

FX Forge is licensed under either of

- the Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE)), or
- the MIT licence ([LICENSE-MIT](LICENSE-MIT)),

at your option. Unless you state otherwise, any contribution you submit for inclusion in
FX Forge is dual licensed as above, without additional terms.

Fetched dependencies, including gamegui and its DejaVu Sans font, keep their own licenses.
