# FX Forge — design

FX Forge is an editor for game visual effects. An effect is a timeline of tracks; each track
contributes one kind of content for a span of time. The editor shows the effect in a 3D viewport
while you edit it, and saves it as a JSON `.fxeffect` file a game can load with the same runtime
library the editor uses.

## Goals

- Tracks of several kinds on one timeline: dynamic particles, prebaked particles, glTF meshes with
  their animations, sounds, events, and the forces and colliders that act on particles.
- Blending at every level: per-track opacity (weight curve plus fade in / fade out), render blend
  modes (alpha, additive, premultiplied, multiply, screen, subtract, cutout) and, on mesh tracks,
  blending between two animation clips over time.
- Events keyed on the timeline that the runtime reports to the game (and the editor logs).
- Deterministic playback: the same effect at the same time gives the same frame, so scrubbing,
  baking and screenshots are repeatable.
- The runtime (`fxcore`) has no GPU or UI dependency; the renderer (`fxrender`) is Vulkan; the
  editor UI is [gamegui](https://github.com/bagobor/gamegui).

## Modules

| Module | Depends on | Contents |
| --- | --- | --- |
| `fxcore` | glm, nlohmann/json, cgltf, stb_image, miniaudio | Effect model, curves, JSON I/O, particle simulation, bake caches, glTF models and animation, effect player, audio, transform and view gizmo maths |
| `fxrender` | fxcore, Vulkan, vsd-render (optional) | Vulkan context helpers, the viewport renderer interface and its vsd and classic backends |
| `fxforge` (app) | fxrender, gamegui (guilib + Vulkan device), GLFW | The editor |
| `fxcore_tests` | fxcore, doctest | Headless unit tests |

## Effect model

```
Effect { name, duration, loop, loopCrossfade, glow: { strength, threshold, radius },
         tracks[], stages[], parameters[] }
Parameter { name, type (number | color), value, min, max | color,
         links: [{ track, property, mode (multiply | replace | add), from, to }] }
Stage  { name, start, loop, crossfade }
Track  { id, name, enabled, solo, start, end, fadeIn, fadeOut,
         weight: Curve<float>, tint: Curve<vec4>, blend: BlendMode,
         transform: { position, rotation (Euler degrees), scale : Curve<vec3> },
         data: variant<Particles, BakedParticles, Mesh, Sound, Events, Force, Collider, Decal,
                       Ribbon, Light> }
```

Every curve is a list of keys (time, value, interpolation: step / linear / smooth). A curve with no
keys returns its constant value. Track curves (weight, tint, transform, volume, clip blend, clip speed,
force strength, and an emitter's rate, shape sizes, lifetime, speed, gravity, drag and turbulence) run on
the track's local time, `effectTime - start`. Over-life curves of particles (size, colour, speed,
spin, erosion) run on normalised age 0..1.

A mesh track's `speed` is a track curve too, and a rate: the clips are `clipOffset` plus the area
under the curve into their play, so a change of speed never makes them jump. At 0 they hold, and
below 0 they run backwards.

A track is active while `start <= t < end`. Its *envelope* is
`weight(local) * fadeIn ramp * fadeOut ramp`, and scales the alpha of what it draws and the volume
of what it plays. When any track is soloed, only soloed tracks play.

Stages are kept sorted by start. A stage runs to the next stage's start, or to the effect's end.
The file stores them as an optional `stages` array, so effects without stages are unchanged.
`crossfade` and `loopCrossfade` are written only when set; either is held to half its loop. `glow` is
written only when it differs from the default, which is off.

### Track kinds

- **Particles** — an emitter. The simulation steps at a fixed 1/60 s, so a given time always
  gives the same particles.
  - Emission: a rate and a rate scale (curves), and a burst that can repeat at an interval.
  - Shape: point, sphere, hemisphere, cone, box, ring, torus, line or the surface of a model
    (`EmitSurface`: its triangles, picked in proportion to their area). Radius, cone angle, arc
    and box size are curves. A direction mode can replace the shape's own heading.
  - Motion: lifetime / speed ranges, gravity, drag and turbulence (curves), spin, speed and spin
    over life, the start angle range (0 to 0 keeps square sprites square), world or local space, a
    random seed. A moving emitter places each particle where it was when the particle was born
    inside the step, so a fast one leaves an even trail instead of one clump per step.
  - Look: size, colour and erosion over life, a texture or a model per particle, an orientation
    (camera, velocity with stretch, horizontal, vertical), a shading mode (unlit, lit, rim), an
    emissive share and an atlas (tiles played over life, at random, or looped).
  - Simulation: free, dynamic (particles collide with each other) or fluid. See
    [Dynamic and fluid particles](#dynamic-and-fluid-particles).
- **Baked particles** — the frames of a particle simulation stored at a fixed rate (position,
  size, rotation, colour, velocity, atlas tile and erosion per particle, matched by particle id).
  Playback interpolates between frames. A particle track becomes a baked one with *Bake*; the
  cache is a binary `.fxbake` file next to the effect. Version 1 caches, from before tiles and
  erosion, still load. The look stays the source emitter's, so it can change without a re-bake.
- **Mesh** — a glTF 2.0 model (`.gltf` / `.glb`) with node hierarchy, TRS animation and skinning.
  The track plays clip A, optionally blended with clip B by a blend curve, at a speed, looped or
  held. Base colour factor and texture, emissive strength. `glass` (0 solid … 1 clear) and `frost`
  make it see-through glass: vsd-render draws it as its refracting, frosted glass (glowing by the
  emissive strength, through the mesh's texture sets), the classic renderer as a faded mesh in
  alpha blend (other blend modes ignore it there). Double-sided materials stay with the classic renderer.
- **Sound** — a WAV / MP3 / FLAC file played through miniaudio with a volume curve and pitch. The
  editor plays sounds while the effect plays (not while scrubbing).
- **Events** — named keys with a payload string. The player calls the game's handler when playback
  crosses a key; the editor writes them to its event log.
- **Force** — an attractor, repulser, vortex (about the track's +Y) or wind (along its +X), with a
  strength curve, a radius (0 = everywhere), a falloff (constant, linear, inverse square) and an
  absorb radius that removes particles near the centre.
- **Collider** — a plane (solid below its local XZ plane), sphere or box, placed by the track's
  transform, with bounce, friction, a lifetime cost per hit, and an inside mode that keeps
  particles in.
- **Decal** — a texture, or a tile of an atlas, projected from a box along its -Y, with an erosion
  curve, a lit switch and a slope limit. The player reports it as a `DecalDraw`: the box's matrix and
  the look. Renderer3D draws each receiver again (the ground square under the box, then the solid
  meshes) with a shader that works out where the point falls in the box and discards the rest. This
  needs no scene depth texture, so it runs unchanged inside the window's pass of the classic backend
  and after vsd's frame. vsd's glass is already on screen by then, so its depth is written while the
  decals draw and the depth is rebuilt without it afterwards: a decal behind glass does not show. The price is one draw per decal per receiver, which suits a preview; a game
  with many decals would project them from its depth buffer. Its three surface maps sit in a
  descriptor set of their own, cached by the maps' names, with a white texture for each missing one,
  so a decal without maps runs the same maths as before. Depth is parallax occlusion: the shader
  walks down the view ray until it is under the height map, halves the last step, then walks to the
  key light for the shadow. A glow over an alpha decal draws premultiplied, which lets it add light
  where the picture is clear. The browser's planner (`web/src/scene_plan.cpp`) repeats this in
  `planDecals`: a decal there is one instance of the receiver's mesh, with its block in the
  attributes that advance per instance. Its ground
  is a mesh in the render list, which the planner leaves out of the receivers, or decals would land on
  the ground twice.

- **Ribbon** — a band along the last seconds of a path: the track's own, a blade's (the band lies along
  the track's X axis) or each particle's of a free emitter. A track's own path is read from its keys at
  fixed steps, and a particle track keeps the path of each particle while a ribbon follows it, so
  a seek gives the ribbon that playing gives. The player reports ribbons as a particle batch with `ribbon`
  set: each "particle" is a point of a path, and the renderers draw one strip from each point to
  the next by binding the instances twice, one point apart.
- **Light** — a point light or a spot. The player reports the 16 brightest as `LightDraw`s and
  `lightBlock` packs them for the shaders' camera block. `shade` and `shadeSurface` add them to
  meshes, decals and lit particles. vsd-render draws its meshes and the ground with its own lights, so
  over its picture the light pass draws the same triangles again and blends in what the effect's lights
  add with a screen blend. The browser's `bodyFS` uses the same formula in one pass.

Force and collider tracks draw nothing. While their clip plays they act on the particles of every
particle track, whatever is soloed. An emitter chooses how much it feels the forces (`forceScale`),
whether it collides, and its collision radius.

### Parameters

A parameter link names a property by the ids of the reflection table in `properties.cpp`, so any
number or colour a tool can set can be linked, as long as `linkable` allows it. The player keeps a copy of
the effect (`LiveEffect`), applies the links to that copy when a value changes and plays the
copy; the document never changes. A changed emitter is not a changed simulation: particles in the air keep
their state and the next step uses the new values. While the player is paused, or after a seek, the
simulation runs again from the track's start, so a still picture shows the values from the beginning.

## Runtime

`EffectPlayer` binds an `Effect` to per-track state (particle systems, sound handles, last event
time). `advance(dt)` plays forward and fires events; `seek(t)` jumps (re-simulating particles from
the track start at the fixed step) without firing events or sounds. `collect(RenderList&)` fills
draw lists the renderer consumes: mesh draws (node matrices, joint palettes, tint, blend) and
particle batches (per particle: colour, size, rotation, velocity, atlas tile and erosion; per
batch: texture or model, blend, orientation, shading).

Each simulation step gets a `SimEnvironment`: the force fields and collision shapes of the
effect's affector tracks at that step's time, in effect space (`buildEnvironment`). Forces add an
acceleration; colliders run after the move, push the particle back to the surface and reflect its
velocity. Emitter-space particles are taken to effect space for both. The player keeps a copy of
the affector tracks its simulations ran with and re-simulates every particle track when one of
them changes. A bake gets the same environment, so a baked track matches the live one.

### Dynamic and fluid particles

`ParticleSolver` (`src/core/particle_solver.h`) is a position-based solver, run inside the 1/60 s step
in `substeps`. Each substep moves the particles by forces, gravity and drag, pushes them out of the
colliders, corrects the positions `iterations` times, takes the velocity from how far each particle got,
and applies friction and bounce (dynamic) or viscosity and surface tension (fluid). Dynamic particles
correct overlaps with averaged Jacobi contacts; fluid ones keep a rest density (position based
fluids). Neighbours come from a wrapping grid of 65536 cells, sorted within each cell by particle id, so
the order the GPU files them in does not change the sums.

On the CPU the fluid's iterations take nearly all the time, and three things keep them short. Each substep
puts the particles in the order of their cells, so neighbours are close in memory. The neighbour lists are
filled up to a multiple of four with a particle that is far from all, and the loops take four neighbours at
a time (`src/core/four.h`). An iteration keeps each pair's density slope for the second loop. The lanes stay
apart until the end of a sum, so a build without vector instructions gets the same numbers from the same
compiler.
Each particle keeps at most 256 neighbours, spread over all in reach (the samples peak at 59), so a crowd born
in one place cannot fill the memory.

What pushes a particle younger than `kNewborn` out of others hardly changes its speed. An emitter puts
particles down on top of each other, and without this a pour bursts at the mouth.

`EffectPlayer::setSolve` says who solves:

- `Here` (default): `fxcore`, on the CPU. Bakes, exports, `fxtool`, the browser and games use it.
- `Renderer`: the player still emits, on the CPU and with the same random numbers, and hands each batch a
  `SolverStream`: the births, forces and colliders of every step. `GpuParticles` (`src/render`) replays
  the steps it has not run in `sim.slang` and writes the particles' instance buffer, so nothing is read back.
- `Nobody`: the particles fly as free ones. The camera framing uses it, as it needs only a rough extent.

A stream that starts over (a seek back, an edit, a new lap) makes the renderer clear its buffers and run it
from the first step; a long catch-up is submitted in pieces, so a seek does not hold the GPU in one
command buffer. The constants in `sim.slang` repeat those in `particle_solver.h`; change both. The render
test compares the two solvers.

A fluid track with `physics.surface` is drawn as one body of liquid by `FluidSurface`
(`src/render/fluid_surface.h`, `fluid.slang`), in screen space:

1. The solid meshes and the ground go into a depth buffer of its own, so they can hide the liquid.
2. The particles are drawn as soft balls and added up: how thick the liquid is, its colour and alpha.
3. They are drawn again, nearest first, for the distance at which the liquid starts.
4. Three narrow-range blurs melt that distance into one surface. They skip what lies nearer, which keeps a
   stream apart from the pool behind it; a small blur then closes the cracks they leave.
5. The sums are blurred a little. The outline runs where two thirds of the surroundings are liquid, which
   cuts off the bulges of single balls.
6. In the main pass, normals from the smoothed distance give the light, the mirrored room and the bend of a
   copy of the picture behind.

Steps 4 to 6 skip most of the screen. The particles first mark which tiles they touch, about 64 along the
longer side, and each of these steps draws one rectangle per row of tiles, from the first marked one to the
last. A rectangle per tile fits closer and is no faster: its corners cost what it saves. What lies outside
the rows has to be empty in every target, since a blur reads past them. One clear a frame for each target
does that; the later passes load what is there.

The surface goes where the first such batch is in the draw order, and all of them share it. The vsd backend
splits its effects pass there to copy the picture; the classic one draws into the window's pass, has no
copy, and only tints. When a target cannot be made, the tracks are drawn as sprites.

The browser player draws with `fluid.slang` too, cooked for WebGPU and for WebGL 2. The passes' numbers (tiles, blur widths, frame
data) come from `src/render/fluid_screen.h`, which all of them share. The WebGPU player ends its render pass
to copy the picture and opens a second one; the WebGL 2 player blits it. WebGL 2 needs
`EXT_color_buffer_float` for the targets. Godot has no port and draws sprites.

While playing inside a looping stage, `advance` fires events up to the stage's end, then jumps back
to its start; `nextStage()` jumps to the next stage's start instead. The player records each jump
(from, to). A particle track whose clip spans both points replays it: it simulates to `from`, then
shifts its clock to `to` (`ParticleSystem::jumpTo`), so live particles carry on across a lap and
bursts fire again. Sounds are stopped at a jump and start again when playback reaches them. The
effect-level loop wrap without a crossfade resets every simulation.

A loop with a crossfade X (a looping stage's, or the effect's `loopCrossfade`) overlaps its laps.
When the time reaches `end - X` the player starts a fade, and until `end` the lap from the loop's
start plays too, at `head = start + (time - (end - X))`. The weight `u` runs from 0 to 1 over the
fade. Each particle track runs a second `ParticleSystem` for that lap (its own random sequence and
ids). The ending lap's emission rate is scaled by `1 - u` and the new lap's by `u`, so the total
rate stays level. Bursts are not scaled: each lap fires its own. Meshes and baked tracks are drawn
at both times, with alpha scaled by `1 - u` and `u`. Sounds get a second voice with equal-power
gains (`cos`/`sin` of `u * pi/2`). Events fire once a lap: the ending lap fires those it crosses,
and the new lap fires those near its start. At `end` the player makes an overlapped jump to
`start + X`. The new lap's simulation takes over the ending lap's particles
(`ParticleSystem::absorb`) and goes on as the track's simulation. Its sound voices take over too,
and the ending lap's stop. A lap of a crossfaded loop is therefore `length - X` long.
`nextStage()` during a fade stops it, and the particles of both laps carry on.

A game can move tracks along paths it works out each frame, such as a projectile's flight:
`drive(name, transform)` replaces the authored transform of the track called `name`, and of every
track called `name`, a space and more ("packet" moves "packet core" and "packet trail"). The
authored keys stay as the preview the editor and fxplay show. The player keeps, per driven track,
where the last `collect` left it and where the latest `drive` put it. While `collect` simulates the
time advanced since the last one, a driven emitter moves between the two by the share of that
playback a step has done, counted across loop jumps and per lap in a crossfade; the weight lerps
the translation and the basis. A driven emitter keeps its motion through a loop jump, and a drive
that begins or ends cuts it, so no streak joins the authored and driven places. Particle,
baked and mesh tracks follow the driven transform; forces and colliders keep their animation. A
line emitter driven with an X scale spans that distance: a beam between two points. `undrive`
gives a track its animation back. A seek, a stop, or a move while paused is a jump: no streak. A game
holds a projectile in a looping flight stage and calls `nextStage()` when it lands.

A looping sound track that spans a whole loop (`soundRunsThroughLoop`) is the exception: it keeps
one voice through the seam, with or without a crossfade, and gets no second voice. Its file loops on
its own, so a seamless file plays seamlessly however long the lap is. Otherwise each lap would
restart it at the same point and only the lap's length of the file would ever be heard.

Assets (models, textures, bake caches) load through an `AssetCache` that resolves relative paths
against the effect's folder, then the search paths the host adds.

## Renderer

One Vulkan device, shared by the 3D renderers and gamegui's Vulkan render device. The swapchain
render pass has colour + depth, and the GUI draws in it.

The editor sees the 3D viewport only through `ViewportRenderer` (`src/render/viewport_renderer.h`):
`prepare(frame)` is called after the frame's command buffer begins and before the window's pass,
so a backend may render offscreen there; `record(cmd)` draws into the viewport's rectangle inside
the pass. `Context::beginFrame()` begins the command buffer and `beginPass()` the window pass. Two
backends:

- `vsd` (default, `src/render/vsd_viewport_renderer.cpp`): wraps the window's device in a
  `vsd::Device` and renders a `vsd::Renderer` into one sRGB image per frame in flight, which a
  blit pipeline draws into the viewport. The scene is a ground plane with vsd's grid plus one
  object per solid (or glass), lit, unskinned mesh node, keyed by (track, node); glass nodes get a
  transparent vsd material whose transparency is fixed when the scene is built, and glass
  appearing or going builds a new renderer, as it changes vsd's passes; transforms and tints are
  updated per frame with `setObjectTransform` / `editMaterial`, and the scene is rebuilt only when a
  new node or model appears. Everything else (particles, skinned or emissive or see-through
  meshes, gizmo lines, the axes) is drawn by `Renderer3D` after vsd's frame, in a render pass of
  the backend's own on the image's UNORM view (the bytes the window shows) with its own depth
  buffer. The shaders write display colours there exactly as into the window, so effects look as
  in `classic`; drawn inside vsd's HDR scene pass instead, they went through its Reinhard
  tonemap, which shows white at half and dims additive stacks. Depth comes from a prepass in the
  same render pass: vsd's solid mesh nodes (`Renderer3DFrame::depthOnlyNode`) and its ground
  (`groundDepth`) are drawn with colour writes off, so effects behind them are hidden. Glass
  writes no depth, as in `classic`. vsd's shadow pass still calls `Renderer3D::recordShadow`
  through `setShadowDraw`, so Renderer3D's casters shadow vsd's meshes and ground.
- `classic`: `Renderer3D` straight into the window pass, clearing the rectangle to the effect's
  preview background.

`Renderer3D` targets any render pass (`setTarget`) and can skip the mesh nodes another backend
draws (`Renderer3DFrame::skipNode`), or draw them to depth only (`depthOnlyNode`).

Pipelines: grid lines, meshes (one vertex layout with joints and weights; skinning from a storage
buffer palette), sprite particles (instanced quads) and mesh particles (a model's primitives
drawn instanced, each instance turned by a quaternion), each with the seven blend modes. Screen
is `ONE, ONE_MINUS_SRC_COLOR` on premultiplied output, subtract is a reverse-subtract, and cutout
writes depth without blending and discards below half alpha. Sprite orientation, atlas tiles,
erosion and the lit / rim shading are done in the particle shaders from one 128-byte push
constant block per batch. Shaders are Slang, in one module (`src/render/shaders/fx.slang`) with a
technique per pipeline family (`line`, `mesh`, `particle`, `particleMesh` and the shadow casters
`meshShadow`, `particleMeshShadow` and their multiview twins), cooked at build time by
[slang-effects](https://github.com/bagobor/slang-effects)' `sfxc` into a package of SPIR-V,
bindings, vertex inputs and render state, which is compiled into the binary. `sfx::vk::Effect`
makes the pipelines from it; the blend mode, depth write and topology of each pipeline are a
`sfx::StateOverride` on the technique's one pass. A second cook without the multiview casters
(`fx_single`) is used on devices without multiview. The package has one push block, so meshes
(`MeshPush`) and particles (`ParticlePush`) share its 128 bytes and the shaders read either
layout from it.

An effect with `glow.strength` above 0 takes another way to the screen. `GlowView`
(`glow_view.*`) has `Renderer3D` draw into an RGBA16F picture, over vsd's frame or the
background, and `Renderer3DFrame::hdr` keeps the shaders from cutting colours off at 1. `glow.slang`
then takes the light above the threshold at half size, halves it down a chain of levels, and
blurs it back up, each level mixed with the coarser ones by a weight that `radius` sets
(`glow_levels.h`, shared with the browser). The levels are counted from the picture's height, so a
glow covers the same part of the picture at any size. The last pass puts the result in the
view: `c + (1 - c) * (1 - exp(-light))` with `c` the picture held to 0..1. Colours that were in range stay as they
were and the light only fills what is left up to white. A filmic curve over the whole picture was
tried first and washed out the authored colours. With glow off none of these passes exist and the
picture is byte for byte what it was. Turning it on or off remakes `Renderer3D`'s pipelines, as they draw
in another render pass.

The browser does the same with `web/src/glow_renderer.*` (WebGPU) and `glow_renderer_gl.*`
(WebGL 2) from the same shader.

The browser's WebGPU backend uses the same sources. `web/CMakeLists.txt` cooks `fx_web.slang` and
`fluid.slang` to WGSL with `FX_WEB` defined, and `sfx::wgpu::Effect` makes the pipelines and bind
groups from the packages. `fx_web.slang` includes `fx.slang` and adds what vsd-render draws
natively: lit bodies, the depth of the solids, the background. `FX_WEB` changes three things. A
texture and its sampler are two bindings, since WGSL has no combined ones; the push block is a
uniform slot with a dynamic offset; the shadow casters are left out. The cooker is a program of the
build machine: `web/build.sh` compiles it unless `SFXC_EXE` names one.

WebGL 2's shaders come from the same files. `sfxc` cooks them once more with `FX_GL` on top of
`FX_WEB`, and `tools/wgsl2glsl`, a small Rust program over naga, turns that WGSL into GLSL ES 3.00
in two headers. cargo builds it unless `WGSL2GLSL_EXE` names one. `FX_GL` changes what the API
forces: joints come from a texture, since WebGL 2 has no storage buffers; the push block spells out
its integers, since naga cannot read floats of a uniform array as bits; and `fluid.slang` puts depth
in -1 to 1 and rows from the bottom. naga names blocks and samplers after their bindings, so
the headers list each stage's names beside the Slang ones, and `glProgram` binds by those.
Attribute locations are read from the headers at compile time.

With `FXFORGE_HOT_RELOAD` the editor also cooks `fx.slang` in process through slang-effects'
`sfx::Reloader` (the first cook on a worker thread in interactive runs). It polls the reloader
once a frame, before anything is recorded; a new package goes to
`ViewportRenderer::reloadShaders`, which waits for the GPU and remakes the main and shadow
pipelines from it (`Renderer3D` keeps the package `m_fxMain` and `m_fxShadow` are made from). The
descriptor set layouts stay those of the package the renderer started with (`m_fx`), since every
descriptor set was allocated with them; a package whose merged bindings or push range differ is
refused, as is one that cannot make a pipeline, and the old pipelines draw on. A failed cook's
diagnostics are listed in the viewport until a cook succeeds.

## Editor

The UI is a gamegui XML layout (`data/editor/layout.xml`) with Luau glue (`layout.lua`). Editor
operations are C++ functions bound into a `fx` Lua table: `fx.cmd(name)` for toolbar commands,
`fx.draw(panel)` from `On_Draw`, `fx.menu(id, index)` from gamegui's context menu. The toolbar,
timeline, curve editor, inspector and viewport overlay are custom
views drawn by C++ through the GUI renderer (`Painter`). The 3D viewport is recorded into the
frame's render pass before the GUI, so the overlay draws over it. The app routes mouse input
itself: presses over a custom view go to that view until release, and everything else goes to
gamegui.

The context menu is the one library widget on screen. Its colours come from a gamegui style sheet
(`data/editor/editor.styles`; item text colours stay in `layout.lua`, as no style reaches them),
and it fades in over 0.1 s as a gamegui animation, which counts as busy for the idle loop. The
custom views take their colours from `theme::` in `draw2d.h`.

- **Toolbar**: new, open, save, save as, undo / redo, play / pause, stop, add track (menu), duplicate,
  delete, bake, unbake, Godot export. Status messages appear in the toolbar, in the place of
  the program's name while they show.
- **File dialogs**: open, save as, the Godot export's folder and the inspector's `Browse...`
  use the system's dialogs through nativefiledialog-extended (`src/editor/file_dialog.*`).
  - A dialog blocks until it is closed. A command only asks for one; the frame loop opens it
    after `glfwPollEvents`, outside the input callback. While it is up the window takes no new
    presses, so input queued behind the click cannot ask for a second dialog.
  - Timed, headless and `--no-dialogs` runs show no dialog: open and the export fall back to a
    menu in the window, and every file command takes its path as an argument. A dialog that
    fails to open (a Linux desktop with no portal) switches the run to the menus.
  - The dialog library starts with the window, before the sound: on Windows the first one to
    start COM on a thread picks its mode, the sound library picks the multithreaded one, and a
    file dialog opened on such a thread hangs.
  - On macOS the Save panel is the editor's own (`file_dialog_mac.mm`): it reads the panel's
    name field as well as its URL, after a panel answered with the suggested name when another
    had been typed.
  - Saving into another folder rewrites the relative names of the effect's files so they lead
    to the same files from there.
  - Paths travel as UTF-8 `std::string`s, as the dialogs, GLFW and gamegui give them. On
    Windows every program carries `cmake/utf8.manifest`, which makes UTF-8 the process's code
    page (Windows 10 1903 and later), so `std::filesystem`, `fopen` and the streams read those
    strings as UTF-8 too. `tests/utf8_path_test.cpp` saves and loads under a Cyrillic folder.
- **Timeline**: a row per track (type chip, name, enable, solo), clip bars you drag to move or
  trim (snapped to 1/60 s; shift disables), fade ramps, key ticks, event markers you drag
  (double-click adds one), a ruler you click or drag to scrub. Alt or middle drag pans, the
  wheel zooms. Right-click opens duplicate / delete / move / bake / unbake.
- **Inspector**: the selected track's properties (or the effect's): numbers (drag to scrub, click
  to type), text (both typed into `TextEdit`, `src/editor/text_edit.*`: caret, selection, word
  jumps, clipboard), toggles, enums and files (drop-down lists: gamegui's context menu placed under the field, or over it where there is more room; a list taller than that room scrolls), vectors, colours. Animatable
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
  - Shape handles are diamonds that the viewport projects itself: an emitter's radius, cone
    angle, box size and line length, a force's radius, and a collider's radius or box size.
    Forces and colliders are drawn as line outlines whether selected or not.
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
real input. `--input` scripts mouse and keys for interaction checks. `--headless` draws the
whole editor offscreen and `--record` saves a video of the run.

## Tools for scripts and agents

The editor is one of three programs. The other two exist so that an effect can be worked on
with no window, by a script or an AI agent, and still be seen.

- **Offscreen drawing** (`vk::Context::initOffscreen`): no surface and no swapchain. Frames go
  to one colour image whose render pass ends in `TRANSFER_SRC`, and `readPixels` copies it
  back. The render pass keeps the window's formats, so the GUI and both viewport backends run
  unchanged. Headless, the editor starts GLFW on its null platform (the window only carries
  the size); the player does not start GLFW at all.
- **`fxplay`** (`src/player`): the player, a camera and a viewport backend, with no GUI. Its
  camera frames what the effect draws over its whole length (the middle 92% of the particles
  on each axis, so stray sparks do not push it away), so a sheet's frames and a video share
  one view. Stills seek and draw; a video plays at a fixed step with `advanceOnce`, which
  leaves a looping stage after one lap.
- **Video** (`src/core/video.*`): a small QuickTime writer, Motion-JPEG frames (stb) and
  16-bit PCM sound, so recording needs no other program. Sound comes from the audio engine in
  offline mode (`AudioEngine::initOffline`): no device, the mix is pulled a frame's worth at a
  time, in step with the picture. Other formats are that `.mov` handed to `ffmpeg`.
- **Contact sheets**: frames tiled into one picture with their times drawn in a built-in 5x7
  font. A model cannot watch a video; a sheet shows build-up, peak and fade at a glance.
- **`fxtool`** (`src/tool`): each tool is a function from JSON arguments to a JSON result
  (`tools.cpp`). The command line and the MCP server (`mcp.cpp`, JSON-RPC over stdio) run the
  same list. Tools work on files and keep no state: load, change, validate, save. They are
  built on `src/core/inspect.*`, which turns the property lists the inspector uses into JSON
  and back, so a new property shows up in the tools with no further work. Drawing tools run
  `fxplay --headless --json` as a child process, started without a shell, which keeps the GPU
  out of the server.
- **Study tools** (`src/tool/study_tools.cpp`): compare, variants and cost. The player draws the
  stills into a scratch folder and `src/core/picture.*` compares them on the CPU. Frames of the
  second effect use the first one's camera, or a change that moves the bounds would move the
  whole picture.
- **Cost** (`fxplay --cost`): the GPU slows its clock when it has little to do, and an effect
  that needs 2 ms at full clock can measure 6. Each frame is therefore drawn twice, with the
  effect and without, and the time of the bare scene around that frame says how fast the GPU
  ran. Times are scaled to the speed the run reached, the bare scene is taken off, and each frame keeps
  its shortest of two or three laps. Fill and overdraw (`src/core/cost.*`) are computed from the
  render list on a 96 by 54 grid, so they need no GPU and repeat exactly. They count a
  sprite's whole square, since the GPU shades the transparent corners too.

## Godot export

`fxtool export-godot` (`src/core/godot_export.*`) turns an effect into a recording that a game
engine replays. A recording was chosen over porting the simulation: the engine side stays a
texture lookup, results match the editor by construction, and forces, colliders and
whatever the simulation gains later need no second implementation.

- **What is recorded.** `bakeForGodot` drives the real `EffectPlayer` and reads its
  `RenderList` at a fixed rate (30 a second by default). Each particle track becomes a float
  texture: column 0 holds the emitter's up axis per frame, every other column is a slot, and a
  frame is four texels down a slot (position and size; colour with the track's tint and
  envelope multiplied in; velocity and rotation, or a quaternion for mesh particles; tile,
  erosion, the particle's random number and a state). A particle keeps its slot for life, so
  the shader can blend two frames of it. A slot stays empty for one frame between two
  particles, or the blend would drag the old one to where the new one is born.
- **Loops.** A baked loop has to repeat without a seam, and particles may live longer than a
  lap. For each looping stage (and for an effect that loops with a crossfade) the bake plays
  the loop as a game would, from its start, until every particle born before the end of one
  whole lap has died. Two clips come out. The intro is what was seen before that lap: the
  first laps as they played, ending in the tails of their particles. The loop is that one lap's
  births followed to their deaths and wrapped round the lap's length, each sample tagged with
  how many times it wrapped. Played back, lap `n` shows the samples that wrapped at most `n`
  times, so the loop fills up as it did in the editor and then repeats. The crossfade's
  hand-over between emitters is in the recording, as the player produced it.
  An effect that loops with no crossfade needs none of this: its simulations restart at the
  wrap, and the timeline's own clip repeats.
- **Meshes.** A mesh track's model is rewritten at the JSON level: its animations are replaced
  by one clip, `fx`, holding translation, rotation and scale per frame for every node the
  track's clips move, with the blend between two clips already applied. Skins, meshes and
  materials are untouched, so any glTF importer plays it. The track's own transform and tint
  go into the bundle as fourteen floats a frame.
- **Decals.** A decal track is fifteen floats a frame (position, rotation, size, colour, which
  picture) driving a Godot `Decal`. Godot takes whole pictures, so each atlas tile the track shows
  is cut out into its own file; a glow's is multiplied by its alpha, which Godot's emission ignores.
  Surface maps are cut the same way. `relief` and `roughness` have no field in Godot, so they go
  into the pixels, and a mirrored tile's normals have their red turned round. The glow curve is a
  list of its own beside the samples, so an older addon still reads the fifteen floats.
- **Ribbons.** A ribbon is a texture of paths: a row block per frame, a column per point, with the
  point's age, colour, width share and direction. A path's points stay where they are while the head
  moves on, so two frames cannot be blended point by point. The addon draws the next recorded
  frame, whose path reaches past the moment shown, and the shader cuts off what lies ahead of it and
  what has grown too old. The recorded span is one frame longer than the trail for that reason. Ribbons
  that follow particles wrap round a loop as their particles do; a ribbon on its own path gets an
  intro of the first laps and one lap that repeats.
- **Lights.** Ten floats a frame, with intensity, tint, envelope and flicker multiplied together.
  The addon uses them twice: as Godot lights for the scene, and in a small texture that the lit
  shaders add up with FX Forge's own falloff (`fx_lights_on`, a port of `lightsOn`).
- **Parameters.** A recording cannot run the simulation again, so only links that act on
  what a track shows stay live. The bake takes those links out of the effect before it plays it, records
  the track without them, and writes each into the manifest as a slot (`tint`, `scale`, `size`,
  `emissive`, `width`, `intensity`, `range`, `volume`) with its mode and range. The addon applies them
  in the player's order. Every other link is baked at the saved value and named in a warning.
- **The bundle.** `<name>.fxbaked`: the bytes `FXGD`, a version, the sizes of the two parts, a
  JSON manifest (tracks, stages, loop regions, events, where each array sits) and one block
  of half or full floats. Textures, models and sounds are files beside it. Times in the
  manifest are rounded to microseconds: a float written as a double (0.6 as 0.60000002) sits
  beside the times a game counts, and a clock between the two is in the wrong stage.
- **The Godot side** (`godot/addons/fxforge`). An import plugin turns the bundle into a
  resource with the textures built. `FxEffect` is a port of `EffectPlayer::advance`: the same
  boundaries, crossfades, loop jumps and events. Particle tracks are a `MultiMesh` each, drawn
  by ports of the particle shaders in `fx.slang`; mesh tracks use a port of `meshFS`, lighting
  included, so an effect brings its look with it. Tracks sort by their order through
  `sorting_offset` under one shared bounding box.
- **Colour.** FX Forge blends display colours in an 8-bit target; Godot blends light and
  encodes at the end. The shaders compute the display colour, clamp it as the 8-bit target
  would, and raise it to 2.2 on the way out. One solid layer then matches exactly. Stacked
  additive layers cannot (a sum of powers is not the power of the sum), so those tracks use a
  lower power, `glow_gamma`, which is right for a glow over a dark grey and adjustable.
  The Compatibility renderer blends display colours too, so there the shaders skip the power
  and undo that renderer's own curve, which crushes dark colours (`fx_out`).
- **Checking it.** `godot/demo/shot.gd` draws a baked effect at given times from fxplay's
  camera, by seeking or by playing, so its sheet sits beside fxplay's.
