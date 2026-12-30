# FX Forge for Godot

Plays effects baked by [FX Forge](../../../README.md) (`fxtool export-godot`). The effect was
simulated when it was exported; this addon replays the recording. Pure GDScript and shaders,
Godot 4 (tested with 4.7.1, Forward+). Decal tracks need the Forward+ or Mobile renderer:
Compatibility draws no decals.

## Use

1. Export into a folder of the project:

   ```bash
   fxtool export-godot fireball.fxeffect /path/to/project/effects
   ```

2. Copy this folder to `res://addons/fxforge` and enable "FX Forge" under Project Settings,
   Plugins. Godot imports `effects/fireball.fxbaked` as an `FxBakedEffect`.
3. Add an `FxEffect` node and set its `effect`, in the editor or in code:

   ```gdscript
   var fx := FxEffect.new()
   fx.effect = preload("res://effects/fireball.fxbaked")
   fx.finished.connect(fx.queue_free)
   add_child(fx)
   ```

Move, turn and scale the node like any `Node3D`. Many nodes can share one `FxBakedEffect`.

## Loading without the editor's import

The importer runs only inside Godot's editor. A project the editor never opens, or a file that
arrives after the game shipped (a download, a mod folder), has nothing to import it. Read the
bundle yourself then:

```gdscript
var fx := FxEffect.new()
fx.effect = FxBakedEffect.load_file("user://mods/fireball.fxbaked")
add_child(fx)
```

`load_file` returns null and prints an error when the file is not a bundle this addon reads,
saying whether the bundle or the addon is the older one. `FxBakedEffect.bundle_version(bytes)`
against `FxBakedEffect.BUNDLE_VERSION` tells a game the same before it reads.

It takes the textures, models and sounds beside the bundle from Godot's import when they have
one, and from the files themselves when not: PNG, JPEG and WebP, WAV, MP3 and Ogg, glTF. To load
them your own way, pass a `Callable` that gets a file's path and returns its `Resource`. It is
asked for every file, whether or not `FileAccess` can see it:

```gdscript
fx.effect = FxBakedEffect.load_file(path, func(file: String) -> Resource: return my_loader.load(file))
```

Or pass `FxBakedEffect.lazy` to load none of them while reading. Each is then loaded the way the
default loader would, from the import or the file itself, when an `FxEffect` is given the
effect and builds its tracks. That assignment can stall while the files load, so make it ahead
of the moment the effect plays.

`FxBakedEffect.from_bytes(bytes, base_dir)` does the same for a bundle already in memory. From
C#, call these on the script: `GD.Load<GDScript>("res://addons/fxforge/fx_baked_effect.gd").Call("load_file", path)`.
The editor's importer calls the same function, so there is one reader of the format.

To have `load()` and scenes read bundles that way too, add the addon's loader once,
before anything loads a bundle: in the `_init` of the first autoload in the list, a script
(`.gd`) and not a scene. A bundle read before the loader is there is not read with it: one that
script preloads, one an earlier autoload uses, and one in an autoload scene, which loads with
everything in it before its script runs.

```gdscript
ResourceLoader.add_resource_format_loader(preload("res://addons/fxforge/fx_baked_loader.gd").new(), true)
```

It reads a `.fxbaked` that is there as a file, and lists the bundle's textures, models and sounds
as its dependencies; a bundle the editor imported, which an exported game holds only as its
imported copy, still comes from the import. A project that exports bundles without importing
them must ship the files: add `*.fxbaked` to the export preset's non-resource files. The editor
does not know what such a bundle uses, so export with "Export all resources", or also add the
bundle's `textures/`, `models/` and `sounds/` folders to the resource filter. The addon does not
add the loader itself, as in the editor the importer reads bundles.

## FxEffect

| Property | |
|---|---|
| `effect` | The `.fxbaked` resource |
| `autoplay` | Play on entering the scene (default on) |
| `speed` | Playback speed |
| `tint` | Multiplies every colour; its alpha fades the whole effect and its sounds |
| `glow_gamma` | 1 to 2.2, default 1.8. Additive, screen and subtract tracks: lower is brighter. 2.2 keeps one layer over black as authored. Decals ignore it. |
| `light_direction` | Towards the key light of lit tracks. Effects bring FX Forge's lighting and take none from the scene. |
| `sounds`, `sound_bus` | Play the effect's sounds, and on which bus |
| `preview`, `preview_time` | Play or scrub in the editor |

| Method | |
|---|---|
| `play()`, `pause()`, `stop()` | `stop` also goes back to the start |
| `seek(time)` | Jump without firing events |
| `next_stage()` | Leave a looping stage: playback goes on from the next stage. False when there is none. |
| `seek_stage(index)` | Jump to a stage's start |
| `advance(delta)` | Step by hand; `_process` calls it |
| `get_time()`, `get_duration()`, `is_playing()` | |
| `get_stage()`, `get_stage_count()`, `get_stage_name(index)` | |

| Signal | |
|---|---|
| `event(name, payload, time)` | An event key was crossed. In a loop it fires once a lap. |
| `stage_changed(index, name)` | Playback entered another stage |
| `finished` | An effect that does not loop reached its end |

A stage marked as looping repeats until `next_stage()`; a loop's crossfade plays as in FX
Forge. An effect that loops as a whole repeats until the node is freed or paused.

## Cost

Each particle track is one `MultiMesh` draw with a texture lookup per vertex, whatever the
particle count. During a crossfade, and while a loop's first laps fade into its repeating
lap, a track draws twice. Nothing runs per particle on the CPU.

## The bundle

`<name>.fxbaked` is `FXGD`, three little-endian `uint32` (version, JSON bytes, block bytes),
a JSON manifest and a block of floats. The manifest's offsets count from the block's start.

- `stages`, `events`, `regions` (one per loop: `start`, `end`, `crossfade`, `period`, and
  `loopStart`, the seconds into the loop at which the repeating lap takes over).
- `tracks`, by type:
  - `particles`: `data` (offset, width, height, and `rgbah` for half floats or `rgbaf` for full), `slots`, `texture`
    or `mesh`, blend, orientation, shading. Clips are runs of frames in the texture:
    `linear` (the timeline) and, per region, `intro` and `loop`. Texel `(1 + slot, 4 * frame + k)`
    is, for `k` 0 to 3: position and size; colour; velocity and rotation in degrees (a
    quaternion for mesh particles); tile, erosion, a random number and a state (0 empty,
    otherwise 1 plus the times the sample wrapped round its loop). Texel `(0, 4 * frame)` is
    the emitter's up axis.
  - `mesh`: `scene`, `clip` (`fx` when the model is animated), `samples`: fourteen floats a
    frame (position, rotation as a quaternion, scale, tint).
  - `decal`: `textures` (one per atlas tile shown), `glow`, `normalFade`, `samples`: fifteen
    floats a frame (position, rotation as a quaternion, size, tint, index into `textures`).
    With surface maps also `normals`, `orms` and `emissions`, each as long as `textures`, and
    `emission`, the strength of the last (a number per frame).
  - `sound`: `file`, `pitch`, `loop`, `volume` (a float per frame).

`src/core/godot_export.h` in the FX Forge repository is the reference.
