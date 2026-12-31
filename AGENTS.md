# AGENTS.md

Notes for AI agents (and scripts) working in this repository. People should start with
[README.md](README.md).

## What is here

FX Forge is a game effects editor in C++20. An effect is a `.fxeffect` JSON file: tracks
(particles, meshes, sounds, events, forces, colliders, decals, ribbons, lights) on one timeline, optionally split into
stages. Three programs are built:

| Program | What it is for | Needs |
|---|---|---|
| `build/fxtool` | Read, check and change effect files; MCP server (`fxtool mcp`) | nothing: no GPU, no display |
| `build/fxplay` | Draw an effect alone: window, or `--headless` stills, contact sheets, video | a Vulkan device |
| `build/fxforge` | The editor; scriptable with `--cmd` and `--input`, `--headless` too | a Vulkan device |
| `build/web/site` | The browser player and editor (`web/build.sh`, Emscripten), published to GitHub Pages from `main` | Emscripten 7, Ninja and cargo to build; WebGPU or WebGL 2 to run |

## Build and test

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
```

```bash
ninja -C build
```

```bash
ctest --test-dir build --output-on-failure
```

- `-DFXFORGE_BUILD_EDITOR=OFF` builds only `fxcore`, `fxtool` and the tests (no Vulkan needed).
- `-DFXFORGE_RENDER_TESTS=ON` adds a test that draws offscreen; it needs a Vulkan device.
- The unit tests must stay fast (the whole suite runs in a few seconds).

## Working on an effect

Prefer the tools to editing the JSON by hand: they know the property ids, clamp values to
their ranges and refuse what does not fit.

```bash
build/fxtool info samples/effects/fireball.fxeffect
```

```bash
build/fxtool props samples/effects/fireball.fxeffect "orb fire" color
```

```bash
build/fxtool set my.fxeffect "orb fire" emitter.rate 80 emitter.colorOverLife '{"keys":[[0,[4,2,0.5,1]],[1,[0,0,0,0],"smooth"]]}'
```

```bash
build/fxtool validate my.fxeffect
```

```bash
build/fxtool simulate my.fxeffect
```

Then look at the result. A contact sheet shows the whole effect over time in one picture,
which is the quickest way to judge a change:

```bash
build/fxplay my.fxeffect --headless --sheet /tmp/sheet.png --count 8
```

```bash
build/fxplay my.fxeffect --headless --screenshot /tmp/frame.png --time 1.2 --json
```

Compare a change with the version before it, try several values at once, and check what it
costs (README, "Comparing and measuring"):

```bash
build/fxtool compare before.fxeffect my.fxeffect /tmp/diff.png 0.5 1 2
```

```bash
build/fxtool variants my.fxeffect /tmp/rates.png "orb fire" emitter.rate 20 80 200
```

```bash
build/fxtool cost my.fxeffect particles 2000 fill 12
```

- `cost` exits 1 over a limit. Compare GPU time between versions by `gpuRelative`; `gpuMs`
  moves with the GPU's clock.
- `fxtool schema` lists every track type and property; `fxtool tools` lists every tool.
- `fxtool call TOOL 'JSON'` runs any tool with JSON arguments and prints JSON.
- With the MCP server connected (`.mcp.json` points at `./build/fxtool mcp`), the same tools
  are `describe_effect`, `get_properties`, `set_properties`, `render_sheet` and so on;
  `render_frame`, `render_sheet`, `compare_effects` and `render_variants` return the picture itself.
- `edit_parameters` sets the inputs that a game can change in play, and which properties they act
  on. `fxplay --set NAME=VALUE`, and `parameters` in the render tools, try values.
- A video for a person to watch: `build/fxplay my.fxeffect --headless --record out.mov`.
- For an effect open in an editor window, use `editor_sessions`, `editor_state`, `editor_view`,
  `editor_capture`, `editor_apply` and `editor_action` (README, "Working in an open editor").
  `editor_apply` also adds, copies, moves and removes tracks and sets stages, events and parameters.
  A file tool on that effect changes the file alone. To try them with no window, keep
  `build/fxforge my.fxeffect --headless --listen` running in the background.
- Exit codes everywhere: 0 done, 1 failed, 2 bad arguments.

## Checking a change to the code

- Core, tools: `ctest --test-dir build`.
- Renderer or player: `build/fxplay samples/effects/<name>.fxeffect --headless --sheet out.png`
  for each sample you touched, and look at the picture. Add `--validation` to run the Vulkan
  validation layers (with Homebrew on macOS also set `DYLD_LIBRARY_PATH=/opt/homebrew/lib`);
  any `[vulkan]` line on stderr is a failure.
- Editor UI: `build/fxforge <effect> --headless --screenshot out.png`, with `--select N`,
  `--curve ID`, `--cmd NAME` and `--input "click X Y;key z cmd;shot f.png"` to drive it.
  `build/fxforge --list-commands` lists the commands. Headless and timed runs ignore the real
  mouse and keyboard.
- File commands in a timed or headless run never open the system's file dialog. Give the file:
  `--cmd "open FILE"`, `--cmd "save-as FILE"`, `--cmd "export-godot FOLDER"`. Without one, Open
  and the Godot export show a menu in the window that `--input` can click. `--no-dialogs` gives
  an interactive run the same menus.
- The system dialogs themselves (`src/editor/file_dialog.*`, nativefiledialog-extended) need a
  person or a screen-driving tool: start the editor in a window and click Open, the Godot
  button, or run it with `--cmd save-as`.
- Compare the `vsd` and `classic` viewport backends with `--renderer`.
- Browser player (`web/`): `web/build.sh`, serve `build/web/site` on localhost and open it; add
  `?renderer=webgl` to check the WebGL 2 fallback. `Module._fxweb_seek(T)` and
  `Module.UTF8ToString(Module._fxweb_state())` in the page's console seek and report. Its
  WebGPU shaders are `fx.slang` itself, cooked to WGSL through `fx_web.slang`, which adds the
  passes vsd-render does natively; `#ifdef FX_WEB` marks what differs. The WebGL 2 ones come from
  the same files: cooked with `FX_GL` too, then turned into GLSL by `tools/wgsl2glsl` (Rust, naga).
  `build/web/web/shaders/fx_gl_glsl.h` has the result. The C++ finds attributes, blocks and textures
  by their Slang names, so a rename there must reach `scene_renderer_gl.cpp` or `fluid_renderer_gl.cpp`.
- An entry point in a `.slang` file must not call another one: `sfxc --target wgsl` then never
  ends. Put the shared code in a plain function (`skinnedMesh`).
- Two more traps of Slang's WGSL. A struct with a `nointerpolation` field must not go to a plain
  function: pass the fields (`reliefDepth`), or the browser rejects the shader. `-(1.0 - v)` of a
  vector loses its brackets and draws the wrong colour with no error: write `v - 1.0`.
- Dynamic and fluid particles are solved twice: `src/core/particle_solver.cpp` (CPU) and
  `src/render/shaders/sim.slang` (GPU). Change both, constants included; `render_headless` compares them.
- The liquid surface (`src/render/fluid_surface.*`, `fluid.slang`) is drawn by the browser player from the
  same `fluid.slang`, with WebGPU and with WebGL 2 (`FX_GL`: rows from the bottom, clip space from -1). Godot draws such a track's sprites. After a change to its look, check the sample with `surface` off too.
- Glow (`Effect::glow`, `glow.slang`, `glow_levels.h`) is drawn by both desktop backends and both browser
  ones. With `strength` 0 an effect must draw the same bytes as before: compare stills against `main` after a
  change. Switching it on or off remakes pipelines, so do not do it every frame.
- Browser editor (`web/editor.html`, target `fxedit`): `src/editor` built with
  `FXFORGE_NO_VULKAN`, so a change there that touches Vulkan, files or threads needs a guard
  and a `web/build.sh` run. `Module.ccall('fxedit_command', null, ['string'], ['play'])` runs
  an editor command from the console. Clicks without a mouse move before them (headless
  tools, taps) work only because `editor.html` and `index.html` send one: keep those listeners.
- The live session: its requests and tools are unit tests (`tests/live_*_test.cpp`);
  `tests/live_test.py` drives two headless editors (`ctest -R editor_live`, with the render
  tests on). A new request goes in `src/editor/live_commands.cpp`, not in the app.

## Godot export

`build/fxtool export-godot FILE DIR [FPS]` bakes an effect into `DIR/<name>.fxbaked` (plus
textures, models and sounds); the addon in `godot/addons/fxforge` plays it. The editor's
`export-godot` command (the Godot button, Cmd+E) runs the same bake on the open effect. The bake is
`src/core/godot_export.cpp`, its tests `tests/godot_export_test.cpp`.

- `kGodotBundleVersion` and the addon's `BUNDLE_VERSION` change together. The addon reads its own version only.
- After changing the bake or the addon, compare Godot with `fxplay` at the same times and
  camera (`fxplay --json` prints both; use `--renderer classic --no-grid`):

```bash
godot/export_samples.sh
```

```bash
godot --headless --path godot --import
```

```bash
godot --path godot --script res://demo/shot.gd -- effect=res://effects/fireball.fxbaked times=0.5,1,2 camera=0.556,1.227,-0.014,7.05,35,22 out=/tmp/godot_sheet.png
```

- `godot --headless --path godot --script res://tests/bundle_test.gd`, after the bake and the
  import above, reads every bundle in `godot/effects` with the addon and checks it against its
  manifest. Without the import it skips the imported checks; `-- require_import=1` fails them
  instead. CI runs it on Linux with that argument, and also fails it when the log has a
  `SCRIPT ERROR` (a script error is not a failed check): look for one when you run it.
- `shot.gd` needs a window (no `--headless`: nothing is drawn then). `play=1` plays through
  loops and stages instead of seeking, and `next=5,7` calls `next_stage()` after those frames.
- The shaders in the addon are ports of `src/render/shaders/fx.slang`: change both together.
- `godot/effects` and `godot/.godot` are generated and ignored by git.

## Conventions

- Tabs for indentation; comments say why, not what.
- `src/core` must not depend on Vulkan, GLFW or gamegui.
- `fxtool mcp` writes only protocol messages to stdout; anything else goes to stderr.
- Samples are generated: change `tools/gen_samples.py`, not the files in `samples/`.
- Do not modify fetched dependencies under `build/_deps`.
