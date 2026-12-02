# FX Forge — design

FX Forge is an editor for game visual effects. An effect is a timeline of tracks; each track
contributes one kind of content for a span of time. The editor shows the effect in a 3D viewport
while you edit it, and saves it as a JSON `.fxeffect` file a game can load with the same runtime
library the editor uses.

## Goals

- Tracks of several kinds on one timeline: dynamic particles, prebaked particles, glTF meshes with
  their animations, sounds and events.
- Blending at every level: per-track opacity (weight curve plus fade in / fade out), render blend
  modes (alpha, additive, premultiplied, multiply) and, on mesh tracks, blending between two
  animation clips over time.
- Events keyed on the timeline that the runtime reports to the game (and the editor logs).
- Deterministic playback: the same effect at the same time gives the same frame, so scrubbing,
  baking and screenshots are repeatable.
- The runtime (`fxcore`) has no GPU or UI dependency; the renderer (`fxrender`) is Vulkan; the
  editor UI is [gamegui](https://github.com/bagobor/gamegui).

## Modules

| Module | Depends on | Contents |
| --- | --- | --- |
| `fxcore` | glm, nlohmann/json, cgltf, stb_image, miniaudio | Effect model, curves, JSON I/O, particle simulation, bake caches, glTF models and animation, effect player, audio, transform and view gizmo maths |
| `fxrender` | fxcore, Vulkan | Vulkan context helpers, 3D renderer for meshes, particles and the grid |
| `fxforge` (app) | fxrender, gamegui (guilib + Vulkan device), GLFW | The editor |
| `fxcore_tests` | fxcore, doctest | Headless unit tests |

## Effect model

```
Effect { name, duration, loop, tracks[] }
Track  { id, name, enabled, solo, start, end, fadeIn, fadeOut,
         weight: Curve<float>, tint: Curve<vec4>, blend: BlendMode,
         transform: { position, rotation (Euler degrees), scale : Curve<vec3> },
         data: variant<Particles, BakedParticles, Mesh, Sound, Events> }
```

Every curve is a list of keys (time, value, interpolation: step / linear / smooth). A curve with no
keys returns its constant value. Track curves (weight, tint, transform, rate, volume, clip blend)
run on the track's local time, `effectTime - start`. Over-life curves of particles (size, colour)
run on normalised age 0..1.

A track is active while `start <= t < end`. Its *envelope* is
`weight(local) * fadeIn ramp * fadeOut ramp`, and scales the alpha of what it draws and the volume
of what it plays. When any track is soloed, only soloed tracks play.

### Track kinds

- **Particles** — a CPU emitter: rate (with a rate curve), one optional burst, a shape (point,
  sphere, cone, box, ring), lifetime / speed / spin ranges, gravity, drag, turbulence, size and
  colour over life, velocity stretch, world or local space, a texture and a random seed. The
  simulation steps at a fixed 1/60 s, so a given time always gives the same particles.
- **Baked particles** — the frames of a particle simulation stored at a fixed rate (position,
  size, rotation, colour, velocity per particle, matched by particle id). Playback interpolates
  between frames. A particle track becomes a baked one with *Bake*; the cache is a binary
  `.fxbake` file next to the effect.
- **Mesh** — a glTF 2.0 model (`.gltf` / `.glb`) with node hierarchy, TRS animation and skinning.
  The track plays clip A, optionally blended with clip B by a blend curve, at a speed, looped or
  held. Base colour factor and texture, emissive strength.
- **Sound** — a WAV / MP3 / FLAC file played through miniaudio with a volume curve and pitch. The
  editor plays sounds while the effect plays (not while scrubbing).
- **Events** — named keys with a payload string. The player calls the game's handler when playback
  crosses a key; the editor writes them to its event log.

## Runtime

`EffectPlayer` binds an `Effect` to per-track state (particle systems, sound handles, last event
time). `advance(dt)` plays forward and fires events; `seek(t)` jumps (re-simulating particles from
the track start at the fixed step) without firing events or sounds. `collect(RenderList&)` fills
draw lists the renderer consumes: mesh draws (node matrices, joint palettes, tint, blend) and
particle batches (billboards with colour, size, rotation, velocity).

Assets (models, textures, bake caches) load through an `AssetCache` that resolves relative paths
against the effect's folder, then the search paths the host adds.

## Renderer

One Vulkan device, shared by the 3D renderer and gamegui's Vulkan render device. The swapchain
render pass has colour + depth. The GUI draws in that pass; the viewport window registers an
after-render callback that sets its own viewport and scissor, clears depth (and colour) inside the
window's rectangle and draws the scene there, so the 3D view composes with the GUI in z-order.

Pipelines: grid lines, meshes (one vertex layout with joints and weights; skinning from a storage
buffer palette) and particles (instanced camera-facing or velocity-stretched quads), each with
the four blend modes. Shaders are GLSL compiled to SPIR-V at build time with `glslangValidator`.

## Editor

The UI is a gamegui XML layout (`data/editor/layout.xml`) with Luau glue (`layout.lua`). Editor
operations are C++ functions bound into a `fx` Lua table: `fx.cmd(name)` for toolbar commands,
`fx.draw(panel)` from `On_Draw`, `fx.menu(id, index)` from gamegui's context menu. The toolbar,
timeline, curve editor, inspector and viewport overlay are custom
views drawn by C++ through the GUI renderer (`Painter`). The 3D viewport is recorded into the
frame's render pass before the GUI, so the overlay draws over it. The app routes mouse input
itself: presses over a custom view go to that view until release, and everything else goes to
gamegui.

- **Toolbar**: new, open (menu of `.fxeffect` files), save, undo / redo, play / pause, stop,
  add track (menu), duplicate, delete, bake, unbake. Status messages appear in the toolbar.
- **Timeline**: a row per track (type chip, name, enable, solo), clip bars you drag to move or
  trim (snapped to 1/60 s; shift disables), fade ramps, key ticks, event markers you drag
  (double-click adds one), a ruler you click or drag to scrub. Alt or middle drag pans, the
  wheel zooms. Right-click opens duplicate / delete / move / bake / unbake.
- **Inspector**: the selected track's properties (or the effect's): numbers (drag to scrub, click
  to type), text, toggles, enums and files (a `...` menu), vectors, colours. Animatable
  properties have a key diamond that keys the value at the playhead. Clicking the label opens the
  curve in the curve editor. Alt+wheel steps a value.
- **Curve editor**: one polyline per component, keys you drag (cmd keeps the time), double-click
  to add a key, right-click for interpolation, delete, clear and fit. Colour curves show their
  gradient. Over-life curves have an age probe on the ruler.
- **Viewport**: orbit (left drag), pan (shift / right / middle drag), zoom (wheel), F to frame, G
  for the grid. The overlay shows stats, track problems and a log of fired events.
- **Gizmo**: an ImGuizmo-style manipulator (`src/core/gizmo.*`, unit tested in
  `tests/gizmo_test.cpp`).
  - It has move, rotate and scale handles, in world or local space, with optional snapping.
  - It works on plain values: position, YXZ Euler degrees and scale.
  - It describes itself as 2D lines and triangles in screen units, so it has no GPU or UI
    dependency. The viewport overlay draws them with `Painter`, on top of the 3D image.
  - Picking is in screen space against those shapes, with a constant size on screen.
  - Each drag type resolves the mouse its own way:
    - Axis drags meet the plane through the axis that faces the camera most.
    - Rotation uses the angle in the ring's plane, or the screen tangent when the ring is
      edge-on.
    - The new rotation is turned back into Euler angles nearest the previous ones, so values
      keep counting past ±180.
  - The editor writes only the components the drag changed, through the property reflection
    (`findProperty` + `setValue`). An animated property gets a key at the playhead.
  - Emitter shape handles (radius, cone angle, box size) are diamonds that the viewport
    projects itself.
- **View gizmo**: an ImViewGuizmo-style orientation widget (`src/core/view_gizmo.*`, tested in
  `tests/view_gizmo_test.cpp`).
  - The world axes are balls placed by the view matrix's rotation only, drawn back to front,
    with the nearest one picked first.
  - Clicking a ball turns the camera to look from that axis, and clicking it again flips to the
    other side. The turn is a short eased move of the orbit camera's yaw and pitch, stepped by
    the frame's dt, so timed runs stay deterministic.
  - The yaw takes the short way round. Top and bottom keep the nearest quarter-turn yaw and stop
    at ±89.9° pitch, because the orbit camera keeps +Y as up.
  - Dragging the widget orbits. The zoom and pan buttons under it drag like the wheel and the
    right mouse button.
- **Undo / redo**: snapshots of the effect JSON, one per finished gesture (up to 200).

Command line: `fxforge [effect] [--time t] [--play] [--select n] [--curve id] [--cmd name]...
[--frames n] [--screenshot out.png] [--mute] [--validation] [--input "steps"]`. Timed runs
(`--frames` / `--screenshot`) step at a fixed 1/60 s, don't take the keyboard focus and ignore
real input. `--input` scripts mouse and keys for headless interaction checks.
