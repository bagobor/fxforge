# FX Forge for Godot

Plays effects baked by [FX Forge](../../../README.md) (`fxtool export-godot`). The effect was
simulated when it was exported; this addon replays the recording. Pure GDScript and shaders,
Godot 4 (tested with 4.7.1, Forward+).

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

## FxEffect

| Property | |
|---|---|
| `effect` | The `.fxbaked` resource |
| `autoplay` | Play on entering the scene (default on) |
| `speed` | Playback speed |
| `tint` | Multiplies every colour; its alpha fades the whole effect and its sounds |
| `glow_gamma` | 1 to 2.2, default 1.8. Additive, screen and subtract tracks: lower is brighter. 2.2 keeps one layer over black as authored. |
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
  - `sound`: `file`, `pitch`, `loop`, `volume` (a float per frame).

`src/core/godot_export.h` in the FX Forge repository is the reference.
