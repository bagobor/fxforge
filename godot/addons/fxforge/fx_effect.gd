@tool
class_name FxEffect
extends Node3D
## Plays an effect baked by FX Forge (fxtool export-godot).
##
## Nothing is simulated here: particles are frames in a texture that a shader
## blends, meshes play one baked animation, and this script keeps the time. It
## follows FX Forge's own player (src/core/player.cpp): stages, loops that
## repeat until [method next_stage], crossfades between laps, events and
## sounds.

## An event key was crossed. [param time] is the key's time in the effect.
signal event(name: String, payload: String, time: float)
## Playback entered another stage.
signal stage_changed(index: int, name: String)
## An effect that does not loop reached its end.
signal finished

const _SPRITE_SHADER := preload("fx_sprite.gdshader")
# By file and not by its global name: a project the editor never opened has
# no list of global names yet.
const _BAKED := preload("fx_baked_effect.gd")
const _MESH_PARTICLE_SHADER := preload("fx_mesh_particle.gdshader")
const _MESH_SHADER := preload("fx_mesh.gdshader")
const _BLENDS: Array[String] = ["alpha", "additive", "premultiplied", "multiply", "screen", "subtract", "cutout"]
const _ORIENTS: Array[String] = ["camera", "velocity", "horizontal", "vertical"]
const _SHADINGS: Array[String] = ["unlit", "lit", "rim"]
const _BLEND_MODES: Array[String] = ["blend_mix", "blend_add", "blend_premul_alpha", "blend_mul",
		"blend_premul_alpha", "blend_sub", "blend_mix"]

## The baked effect: a .fxbaked file.
@export var effect: _BAKED:
	set(value):
		effect = value
		if is_inside_tree():
			_build()
## Start playing when the node enters the scene.
@export var autoplay := true
## Playback speed; 1 is the speed it was made at.
@export_range(0.0, 4.0, 0.01, "or_greater") var speed := 1.0
## Multiplies every colour and, through its alpha, the whole effect's opacity.
@export var tint := Color.WHITE
## FX Forge adds glows up as display colours and Godot adds light, so the
## additive, screen and subtract tracks cannot match exactly. 2.2 keeps one
## layer over black as it was made, and faint glows over anything brighter then
## come out too dim; lower values lift them.
@export_range(1.0, 2.2, 0.01) var glow_gamma := 1.8
## Towards the key light of FX Forge's lit tracks, in the world. The effect
## brings its own lighting and takes none from the scene.
@export var light_direction := Vector3(0.4, 1.0, 0.6)
## Play the effect's sound tracks.
@export var sounds := true
@export var sound_bus := &"Master"

@export_group("Editor preview")
## Play in the editor.
@export var preview := false:
	set(value):
		preview = value
		if Engine.is_editor_hint() and is_inside_tree():
			if preview:
				play()
			else:
				pause()
## Scrub the effect in the editor.
@export_range(0.0, 60.0, 0.001, "or_greater") var preview_time := 0.0:
	set(value):
		preview_time = value
		if Engine.is_editor_hint() and is_inside_tree() and not _playing:
			seek(value)

var _manifest: Dictionary = {}
var _fps := 30.0
var _duration := 0.0
var _time := 0.0
var _playing := false
var _tracks: Array[Dictionary] = []
var _stages: Array = []
var _regions: Array = []
var _events: Array = []
# A loop crossfade in progress: from `tail` to `end` the lap from `head` plays too.
var _fade_active := false
var _fade_tail := 0.0
var _fade_end := 0.0
var _fade_head := 0.0
var _fade_length := 0.0
# The loop playback is in (an index into _regions, or -1) and the seconds
# played since it was entered: live particle tracks play by that clock.
var _region := -1
var _region_time := 0.0
var _stage := -2

static var _shaders: Dictionary = {}
static var _quad: QuadMesh
static var _white: ImageTexture


func _ready() -> void:
	_build()
	if autoplay and not Engine.is_editor_hint():
		play()
	elif Engine.is_editor_hint() and preview:
		play()


func _exit_tree() -> void:
	_stop_sounds()	# a voice left playing would outlive the node


func _process(delta: float) -> void:
	if _manifest.is_empty():
		return
	if _playing:
		advance(delta * speed)
	else:
		_apply()


# ---- playback -----------------------------------------------------------------

## Whether the effect is playing.
func is_playing() -> bool:
	return _playing


## The time in the effect, in seconds.
func get_time() -> float:
	return _time


## The effect's length in seconds.
func get_duration() -> float:
	return _duration


## The stage playing now: -1 with none, or before the first.
func get_stage() -> int:
	return _stage_at(_time)


func get_stage_count() -> int:
	return _stages.size()


func get_stage_name(index: int) -> String:
	return _stages[index].name if index >= 0 and index < _stages.size() else ""


## Plays from the current time; an effect that had ended starts again.
func play() -> void:
	if _manifest.is_empty():
		return
	if not _manifest.loop and _time >= _duration - 0.0001:
		seek(0.0)
	_playing = true
	_note_stage()


## Stops where it is. Sounds stop.
func pause() -> void:
	_playing = false
	_stop_sounds()
	_apply()


## Pauses and goes back to the start.
func stop() -> void:
	pause()
	seek(0.0)


## Jumps to a time without firing events.
func seek(time: float) -> void:
	_stop_sounds()
	_fade_active = false
	_time = clampf(time, 0.0, _duration)
	_enter_region(_region_at(_time), _time)
	_note_stage()
	_apply()


## Leaves a looping stage: playback goes on from the next stage's start.
## Returns false when there is no next stage.
func next_stage() -> bool:
	var next := _stage_at(_time) + 1
	if next >= _stages.size():
		return false
	_fade_active = false
	_stop_sounds()
	_time = float(_stages[next].start)
	_enter_region(_region_at(_time), _time)
	_note_stage()
	_apply()
	return true


## Jumps to the start of a stage, by index.
func seek_stage(index: int) -> void:
	if index >= 0 and index < _stages.size():
		seek(float(_stages[index].start))


## Moves time on while playing: fires the events crossed, goes round a looping
## stage until next_stage(), and past the last stage wraps or stops.
## [method _process] calls this; call it yourself to step by hand.
func advance(delta: float) -> void:
	if not _playing or _manifest.is_empty() or delta <= 0.0:
		_apply()
		return
	var duration := maxf(0.001, _duration)
	var left := delta
	var region_before := _region
	# Each round reaches the next boundary: where a crossfade starts, a
	# looping stage's end, where it goes round, or the effect's end.
	for guard in 128:
		if left <= 0.0:
			break
		var boundary := duration
		var loop_start := -1.0
		var loop_end := -1.0
		var crossfade := 0.0
		var stage_loop := false
		var si := _stage_at(_time)
		if si >= 0 and _stages[si].loop:
			var s0 := float(_stages[si].start)
			var s1 := float(_stages[si].end)
			if s1 - s0 > 0.001 and _time < s1:
				boundary = s1
				loop_end = s1
				loop_start = s0
				crossfade = float(_stages[si].crossfade)
				stage_loop = true
		elif si + 1 < _stages.size():
			# stop where the next stage starts, to see whether it holds
			var next_start := float(_stages[si + 1].start)
			if next_start > _time and next_start < duration:
				boundary = next_start
		if not stage_loop and _manifest.loop:
			loop_start = 0.0
			loop_end = duration
			crossfade = float(_manifest.loopCrossfade)
		if _fade_active and (loop_end < 0.0 or _fade_end != loop_end or _fade_head != loop_start):
			_fade_active = false
		var fade_starts := false
		if loop_end >= 0.0 and crossfade > 0.0 and not _fade_active:
			if _time >= loop_end - crossfade:
				_begin_fade(loop_start, loop_end, crossfade)
			elif loop_end - crossfade <= boundary:
				boundary = loop_end - crossfade
				fade_starts = true
		var to := _time + left
		if to < boundary:
			_fire_lap(_time, to)
			_time = to
			break
		_fire_lap(_time, boundary)
		left = to - boundary
		if fade_starts:
			_time = boundary
			_begin_fade(loop_start, loop_end, crossfade)
			continue
		if _fade_active and boundary >= loop_end:
			# the lap that faded in plays on; its voices take over
			for st in _tracks:
				if st.t.type == "sound" and not _sound_runs_through(st.t, _fade_head, _fade_end):
					_swap_sound_voices(st)
			_time = _fade_head + _fade_length
			_fade_active = false
			continue
		if stage_loop:
			_stop_sounds(loop_start, loop_end)
			_time = loop_start
			continue
		if boundary < duration:
			_time = boundary
			continue
		if not _manifest.loop:
			_time = duration
			_playing = false
			_stop_sounds()
			_apply()
			finished.emit()
			return
		_stop_sounds(0.0, duration)
		_time = 0.0
	var region := _region_at(_time)
	if region != region_before:
		_enter_region(region, _time)
	elif region >= 0:
		_region_time += delta
	_note_stage()
	_apply()


# ---- building -----------------------------------------------------------------

func _build() -> void:
	_clear()
	if effect == null or effect.manifest.is_empty():
		return
	_manifest = effect.manifest
	_fps = float(_manifest.get("fps", 30.0))
	_duration = float(_manifest.get("duration", 0.0))
	_stages = _manifest.get("stages", [])
	_regions = _manifest.get("regions", [])
	_events = _manifest.get("events", [])
	var tracks: Array = _manifest.get("tracks", [])
	for i in tracks.size():
		var state := {"t": tracks[i], "slot": i, "voices": []}
		match tracks[i].get("type", ""):
			"particles":
				_build_particles(state)
			"mesh":
				_build_mesh(state)
			"decal":
				_build_decal(state)
			"sound":
				_build_sound(state)
		_tracks.append(state)
	_time = 0.0
	_enter_region(_region_at(0.0), 0.0)
	_apply()


func _clear() -> void:
	for state in _tracks:
		for voice: Dictionary in state.voices:
			for node: Node in voice.get("nodes", []):
				node.queue_free()
	_tracks.clear()
	_manifest = {}
	_playing = false
	_fade_active = false
	_time = 0.0
	_region = -1
	_stage = -2


func _effect_aabb() -> AABB:
	var b: Array = _manifest.get("aabb", [0, 0, 0, 0, 0, 0])
	var lo := Vector3(b[0], b[1], b[2])
	var hi := Vector3(b[3], b[4], b[5])
	return AABB(lo, hi - lo).grow(0.5)


func _build_particles(state: Dictionary) -> void:
	var t: Dictionary = state.t
	state.data = effect.particle_data[state.slot] if state.slot < effect.particle_data.size() else null
	state.parts = []
	var slots := int(t.get("slots", 0))
	if slots <= 0 or state.data == null:
		return
	if t.has("mesh"):
		var scene := effect.resource_for(t.mesh) as PackedScene
		if scene != null:
			var root := scene.instantiate()
			for found in root.find_children("*", "MeshInstance3D", true, false):
				var instance := found as MeshInstance3D
				if instance.mesh == null:
					continue
				# skinned meshes are drawn as modelled
				var place := Transform3D.IDENTITY if instance.skin != null else _transform_in(instance, root)
				for surface in instance.mesh.get_surface_count():
					var piece := ArrayMesh.new()
					piece.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, instance.mesh.surface_get_arrays(surface))
					var base := Color.WHITE
					var texture: Texture2D = null
					var material := instance.get_active_material(surface) as BaseMaterial3D
					if material != null:
						base = _display_colour(material.albedo_color)
						texture = material.albedo_texture
					state.parts.append({"mesh": piece, "node": place, "base": base, "texture": texture})
			root.free()
	if state.parts.is_empty():
		if _quad == null:
			_quad = QuadMesh.new()
			_quad.size = Vector2(2, 2)
		var texture := effect.resource_for(t.get("texture", "")) as Texture2D
		state.parts.append({"mesh": _quad, "texture": texture, "sprite": true})
	for part: Dictionary in state.parts:
		var multimesh := MultiMesh.new()
		multimesh.transform_format = MultiMesh.TRANSFORM_3D
		multimesh.mesh = part.mesh
		multimesh.instance_count = slots
		for i in slots:
			multimesh.set_instance_transform(i, Transform3D.IDENTITY)
		part.multimesh = multimesh


func _transform_in(node: Node3D, root: Node) -> Transform3D:
	var out := Transform3D.IDENTITY
	var at: Node = node
	while at != null and at != root:
		if at is Node3D:
			out = (at as Node3D).transform * out
		at = at.get_parent()
	if root is Node3D:
		out = (root as Node3D).transform * out
	return out


## The shader for a blend and shading mode; made once and shared.
func _shader(template: Shader, blend: int, shading: int, solid: bool) -> Shader:
	var key := "%s/%d/%d/%s" % [template.resource_path, blend, shading, solid]
	if _shaders.has(key):
		return _shaders[key]
	var modes: Array[String] = [_BLEND_MODES[blend], "unshaded", "cull_disabled", "shadows_disabled"]
	var defines := ""
	if template == _MESH_SHADER:
		if blend == 6:
			modes.append("depth_draw_opaque")
			defines += "#define FX_CUTOUT\n"
		elif solid:
			# nothing of it is see-through: drawn with the scene's solid things
			modes.append("depth_draw_opaque")
			defines += "#define FX_SOLID\n"
		else:
			modes.append("depth_draw_never")
	else:
		modes.append("skip_vertex_transform")
		if blend == 6:
			modes.append("depth_draw_opaque")
			defines += "#define FX_CUTOUT\n"
		else:
			modes.append("depth_draw_always" if solid else "depth_draw_never")
		if shading == 1:
			defines += "#define FX_LIT\n"
		elif shading == 2:
			defines += "#define FX_RIM\n"
	var code := template.code
	# the statement itself: the word also turns up in the file's comments
	var from := code.find("\nrender_mode ") + 1
	var to := code.find(";", from)
	code = code.substr(0, from) + "render_mode " + ", ".join(modes) + code.substr(to)
	code = code.replace("// FX_DEFINES\n", defines)
	var shader := Shader.new()
	shader.code = code
	_shaders[key] = shader
	return shader


func _white_texture() -> Texture2D:
	if _white == null:
		_white = ImageTexture.create_from_image(Image.create_from_data(1, 1, false, Image.FORMAT_RGBA8,
				PackedByteArray([255, 255, 255, 255])))
	return _white


## A glTF material's colour as FX Forge reads it: the file's own numbers,
## which Godot's importer has put through the display curve.
func _display_colour(colour: Color) -> Color:
	return colour.srgb_to_linear()


## The power a blend mode's colours are raised to on the way out.
func _gamma_for(blend: int) -> float:
	return glow_gamma if blend == 1 or blend == 4 or blend == 5 else 2.2


## A second copy of a track's drawing, for the lap that fades in beside the
## one ending. Made when first needed.
func _particle_voice(state: Dictionary, index: int) -> Dictionary:
	while state.voices.size() <= index:
		var t: Dictionary = state.t
		var blend := maxi(0, _BLENDS.find(t.get("blend", "alpha")))
		var shading := maxi(0, _SHADINGS.find(t.get("shading", "unlit")))
		var voice := {"nodes": [], "materials": []}
		for part: Dictionary in state.parts:
			var sprite: bool = part.get("sprite", false)
			var material := ShaderMaterial.new()
			# alpha mesh particles are solid things: they hide what is behind them
			material.shader = _shader(_SPRITE_SHADER if sprite else _MESH_PARTICLE_SHADER, blend, shading,
					not sprite and blend == 0 and shading != 2)
			material.set_shader_parameter("fx_data", state.data)
			material.set_shader_parameter("fx_blend", blend)
			material.set_shader_parameter("fx_emissive", float(t.get("emissive", 0.0)))
			material.set_shader_parameter("fx_soft_edge", float(t.get("softEdge", 0.1)))
			var texture: Texture2D = part.get("texture")
			material.set_shader_parameter("fx_tex", texture if texture != null else _white_texture())
			if sprite:
				var tiles: Array = t.get("tiles", [1, 1])
				material.set_shader_parameter("fx_tiles", Vector2(tiles[0], tiles[1]))
				material.set_shader_parameter("fx_stretch", float(t.get("stretch", 0.0)))
				material.set_shader_parameter("fx_orient", maxi(0, _ORIENTS.find(t.get("orient", "camera"))))
				material.set_shader_parameter("fx_shading", shading)
			else:
				material.set_shader_parameter("fx_base", Vector4(part.base.r, part.base.g, part.base.b, part.base.a))
				material.set_shader_parameter("fx_node", Projection(part.node))
			var node := MultiMeshInstance3D.new()
			node.multimesh = part.multimesh
			node.material_override = material
			# One box for the whole effect, so tracks sort among themselves by
			# their order and not by where each happens to be.
			node.custom_aabb = _effect_aabb()
			node.sorting_offset = float(state.slot) * 0.002
			node.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
			node.visible = false
			add_child(node, false, Node.INTERNAL_MODE_BACK)
			voice.nodes.append(node)
			voice.materials.append(material)
		state.voices.append(voice)
	return state.voices[index]


func _build_mesh(state: Dictionary) -> void:
	var t: Dictionary = state.t
	state.scene = effect.resource_for(t.get("scene", "")) as PackedScene
	state.samples = effect.floats[state.slot] if state.slot < effect.floats.size() else PackedFloat32Array()
	state.count = int(t.samples.count) if t.has("samples") else 0
	state.blend = maxi(0, _BLENDS.find(t.get("blend", "alpha")))
	# Whether it is ever see-through. A track that never is draws with the
	# scene's solid things and hides what is behind it; the choice is made
	# once, as switching shaders while playing stalls a frame.
	var faintest := 1.0
	for f in state.count:
		faintest = minf(faintest, state.samples[f * 14 + 13])
	state.fades = faintest < 0.999 or float(t.get("glass", 0.0)) > 0.0
	for region: Dictionary in _regions:
		if float(region.crossfade) > 0.0 and float(t.start) < float(region.end) and float(t.end) > float(region.start):
			state.fades = true


func _mesh_voice(state: Dictionary, index: int) -> Dictionary:
	while state.voices.size() <= index:
		var t: Dictionary = state.t
		var voice := {"nodes": [], "surfaces": [], "player": null, "length": 0.0}
		if state.scene != null:
			var root := state.scene.instantiate() as Node3D
			if root != null:
				root.visible = false
				add_child(root, false, Node.INTERNAL_MODE_BACK)
				voice.nodes.append(root)
				var clip: String = t.get("clip", "")
				for found in root.find_children("*", "AnimationPlayer", true, false):
					var player := found as AnimationPlayer
					if clip != "" and player.has_animation(clip):
						player.play(clip)
						player.pause()
						voice.player = player
						voice.length = player.get_animation(clip).length
						break
				for found in root.find_children("*", "MeshInstance3D", true, false):
					var instance := found as MeshInstance3D
					if instance.mesh == null:
						continue
					instance.sorting_offset = float(state.slot) * 0.002
					instance.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
					for surface in instance.mesh.get_surface_count():
						# what FX Forge reads of a glTF material: base colour and
						# texture, emission, and whether it blends
						var source := instance.get_active_material(surface) as BaseMaterial3D
						var base := Color.WHITE
						var emission := Color.BLACK
						var texture: Texture2D = null
						var blends := false
						if source != null:
							base = _display_colour(source.albedo_color)
							texture = source.albedo_texture
							blends = source.transparency == BaseMaterial3D.TRANSPARENCY_ALPHA
							if source.emission_enabled:
								emission = _display_colour(source.emission) * source.emission_energy_multiplier
						var material := ShaderMaterial.new()
						material.shader = _shader(_MESH_SHADER, state.blend, 0,
								state.blend == 0 and not state.fades and not blends and base.a >= 0.999)
						material.set_shader_parameter("fx_tex", texture if texture != null else _white_texture())
						material.set_shader_parameter("fx_blend", state.blend)
						instance.set_surface_override_material(surface, material)
						voice.surfaces.append({"material": material, "base": base, "emission": emission})
		state.voices.append(voice)
	return state.voices[index]


func _build_sound(state: Dictionary) -> void:
	var t: Dictionary = state.t
	state.samples = effect.floats[state.slot] if state.slot < effect.floats.size() else PackedFloat32Array()
	var stream := effect.resource_for(t.get("file", "")) as AudioStream
	if stream != null and t.get("loop", false):
		# its own copy, so the file loops for this track alone
		stream = stream.duplicate() as AudioStream
		var wav := stream as AudioStreamWAV
		if wav != null:
			wav.loop_mode = AudioStreamWAV.LOOP_FORWARD
			wav.loop_begin = 0
			wav.loop_end = int(wav.get_length() * wav.mix_rate)
		elif "loop" in stream:
			stream.set("loop", true)
	state.stream = stream


func _sound_voice(state: Dictionary, index: int) -> Dictionary:
	while state.voices.size() <= index:
		var node := AudioStreamPlayer3D.new()
		node.stream = state.stream
		node.bus = sound_bus
		node.pitch_scale = maxf(0.01, float(state.t.get("pitch", 1.0)))
		add_child(node, false, Node.INTERNAL_MODE_BACK)
		state.voices.append({"nodes": [node], "on": false, "ended": false})
	return state.voices[index]


# ---- time ---------------------------------------------------------------------

func _stage_at(time: float) -> int:
	var found := -1
	for i in _stages.size():
		if time >= float(_stages[i].start):
			found = i
	return found


func _note_stage() -> void:
	var now := _stage_at(_time)
	if now != _stage:
		_stage = now
		if now >= 0:
			stage_changed.emit(now, String(_stages[now].name))


## The loop a time is in: a looping stage's, or the effect's own.
func _region_at(time: float) -> int:
	for i in _regions.size():
		var region: Dictionary = _regions[i]
		if int(region.stage) < 0:
			return i
		if time >= float(region.start) and time < float(region.end):
			return i
	return -1


func _enter_region(region: int, time: float) -> void:
	_region = region
	_region_time = time - float(_regions[region].start) if region >= 0 else 0.0


func _begin_fade(loop_start: float, loop_end: float, length: float) -> void:
	_fade_active = true
	_fade_tail = loop_end - length
	_fade_end = loop_end
	_fade_head = loop_start
	_fade_length = length


func _fade_weight() -> float:
	if not _fade_active or _fade_length <= 0.0:
		return 0.0
	return clampf((_time - _fade_tail) / _fade_length, 0.0, 1.0)


func _head_time() -> float:
	return _fade_head + maxf(0.0, _time - _fade_tail)


func _fire_lap(from: float, to: float) -> void:
	_fire_events(from, to)
	# the lap fading in fires its own start, so each event fires once a lap
	if _fade_active:
		_fire_events(_fade_head + (from - _fade_tail), _fade_head + (to - _fade_tail))


func _fire_events(from: float, to: float) -> void:
	for key: Dictionary in _events:
		var at := float(key.time)
		if at >= to:
			break
		if at >= from:
			event.emit(String(key.name), String(key.payload), at)


# ---- drawing ------------------------------------------------------------------

func _apply() -> void:
	if _manifest.is_empty():
		return
	var fading := _fade_active
	var u := _fade_weight()
	var head := _head_time() if fading else 0.0
	for state in _tracks:
		match state.t.type:
			"particles":
				_apply_particles(state, fading, u, head)
			"mesh":
				_apply_mesh(state, fading, u, head)
			"decal":
				_apply_decal(state, fading, u, head)
			"sound":
				_apply_sound(state, fading, u, head)


func _contains(t: Dictionary, time: float) -> bool:
	return time >= float(t.start) and time < float(t.end)


func _apply_particles(state: Dictionary, fading: bool, u: float, head: float) -> void:
	var t: Dictionary = state.t
	if state.parts.is_empty():
		return
	# Up to two clips at once: [clip, frame, alpha, pass].
	var draws: Array = []
	var loops: Variant = null
	if _region >= 0 and not t.get("cache", false):
		var per_region: Array = t.get("regions", [])
		loops = per_region[_region] if _region < per_region.size() else null
		if loops != null:
			# The loop as the player went round it: its first laps as they
			# were, then one lap repeated, each wrap bringing in the
			# particles that had lived that long.
			var region: Dictionary = _regions[_region]
			var intro: Dictionary = loops.intro
			var frame := _region_time * _fps
			if frame < float(intro.frames) - 1.0:
				draws.append([intro, frame, 1.0, 1000000.0])
			var since := _region_time - float(region.loopStart)
			if since >= 0.0:
				var period := maxf(0.0001, float(region.period))
				var lap: Dictionary = loops.loop
				draws.append([lap, fposmod(since, period) / period * float(lap.frames), 1.0, floorf(since / period)])
	else:
		# The timeline itself. A cache blends its two laps through a
		# crossfade; a live track outside every loop has only the one.
		var linear: Dictionary = t.linear
		if _contains(t, _time):
			draws.append([linear, _time * _fps, 1.0 - u if fading else 1.0, 1000000.0])
		if fading and _contains(t, head):
			draws.append([linear, head * _fps, u, 1000000.0])
	for i in maxi(draws.size(), state.voices.size()):
		if i >= draws.size():
			for node: Node3D in state.voices[i].nodes:
				node.visible = false
			continue
		var voice := _particle_voice(state, i)
		var blend := maxi(0, _BLENDS.find(t.get("blend", "alpha")))
		var clip: Dictionary = draws[i][0]
		for node: Node3D in voice.nodes:
			node.visible = true
		for material: ShaderMaterial in voice.materials:
			material.set_shader_parameter("fx_row", int(clip.row))
			material.set_shader_parameter("fx_last", int(clip.rows) - 1)
			material.set_shader_parameter("fx_frame", clampf(draws[i][1], 0.0, float(clip.rows) - 1.0))
			material.set_shader_parameter("fx_alpha", draws[i][2])
			material.set_shader_parameter("fx_pass", draws[i][3])
			material.set_shader_parameter("fx_tint", Vector4(tint.r, tint.g, tint.b, tint.a))
			material.set_shader_parameter("fx_gamma", _gamma_for(blend))
			material.set_shader_parameter("fx_light", light_direction)


func _apply_mesh(state: Dictionary, fading: bool, u: float, head: float) -> void:
	var t: Dictionary = state.t
	var draws: Array = []	# [time, weight]
	if _contains(t, _time):
		draws.append([_time, 1.0 - u if fading else 1.0])
	if fading and _contains(t, head):
		draws.append([head, u])
	for i in maxi(draws.size(), state.voices.size()):
		if i >= draws.size():
			for node: Node3D in state.voices[i].nodes:
				node.visible = false
			continue
		var voice := _mesh_voice(state, i)
		if voice.nodes.is_empty() or state.count <= 0:
			continue
		var local := float(draws[i][0]) - float(t.start)
		var at := clampf(local * _fps, 0.0, float(state.count - 1))
		var a := int(at) * 14
		var b := mini(int(at) + 1, state.count - 1) * 14
		var s := at - floorf(at)
		var n: PackedFloat32Array = state.samples
		var origin := Vector3(n[a], n[a + 1], n[a + 2]).lerp(Vector3(n[b], n[b + 1], n[b + 2]), s)
		var turn := Quaternion(n[a + 3], n[a + 4], n[a + 5], n[a + 6]).normalized().slerp(
				Quaternion(n[b + 3], n[b + 4], n[b + 5], n[b + 6]).normalized(), s)
		var size := Vector3(n[a + 7], n[a + 8], n[a + 9]).lerp(Vector3(n[b + 7], n[b + 8], n[b + 9]), s)
		var colour := Color(n[a + 10], n[a + 11], n[a + 12], n[a + 13]).lerp(
				Color(n[b + 10], n[b + 11], n[b + 12], n[b + 13]), s)
		colour *= tint
		colour.a *= float(draws[i][1])
		var root: Node3D = voice.nodes[0]
		root.transform = Transform3D(Basis(turn) * Basis.from_scale(size), origin)
		root.visible = colour.a > 0.001 or state.blend == 6
		if voice.player != null:
			(voice.player as AnimationPlayer).seek(clampf(local, 0.0, voice.length), true)
		var glass := float(t.get("glass", 0.0))
		var emissive := float(t.get("emissive", 0.0))
		var unlit := 1.0 if t.get("unlit", false) else 0.0
		for surface: Dictionary in voice.surfaces:
			var material: ShaderMaterial = surface.material
			var c: Color = surface.base * colour
			if state.blend == 0:
				c.a *= 1.0 - glass	# no refraction here: glass is see-through
			var glow: Color = (surface.emission + Color(c.r, c.g, c.b) * emissive) * colour.a
			material.set_shader_parameter("fx_color", Vector4(c.r, c.g, c.b, c.a))
			material.set_shader_parameter("fx_emissive", Vector4(glow.r, glow.g, glow.b, unlit))
			material.set_shader_parameter("fx_gamma", _gamma_for(state.blend))
			material.set_shader_parameter("fx_light", light_direction)


# ---- decals -------------------------------------------------------------------

## A Godot Decal lands on whatever the scene has under it, lit as the scene
## lights it; additive and screen tracks become its emission.
func _build_decal(state: Dictionary) -> void:
	var t: Dictionary = state.t
	state.samples = effect.floats[state.slot] if state.slot < effect.floats.size() else PackedFloat32Array()
	state.count = int(t.samples.count) if t.has("samples") else 0
	# the picture of each tile shown, and its surface maps if it has any
	for list: String in ["textures", "normals", "orms", "emissions"]:
		var textures: Array[Texture2D] = []
		for file: String in t.get(list, []):
			textures.append(effect.resource_for(file) as Texture2D)
		state[list] = textures


func _decal_voice(state: Dictionary, index: int) -> Dictionary:
	while state.voices.size() <= index:
		var decal := Decal.new()
		decal.visible = false
		decal.normal_fade = float(state.t.get("normalFade", 0.3))
		decal.albedo_mix = 0.0 if state.t.get("glow", false) else 1.0
		decal.sorting_offset = float(state.slot) * 0.002
		add_child(decal, false, Node.INTERNAL_MODE_BACK)
		state.voices.append({"nodes": [decal]})
	return state.voices[index]


func _apply_decal(state: Dictionary, fading: bool, u: float, head: float) -> void:
	var t: Dictionary = state.t
	var draws: Array = []	# [time, weight]
	if _contains(t, _time):
		draws.append([_time, 1.0 - u if fading else 1.0])
	if fading and _contains(t, head):
		draws.append([head, u])
	for i in maxi(draws.size(), state.voices.size()):
		if i >= draws.size() or state.count <= 0 or state.textures.is_empty():
			if i < state.voices.size():
				(state.voices[i].nodes[0] as Decal).visible = false
			continue
		var decal := _decal_voice(state, i).nodes[0] as Decal
		var at := clampf((float(draws[i][0]) - float(t.start)) * _fps, 0.0, float(state.count - 1))
		var a := int(at) * 15
		var b := mini(int(at) + 1, state.count - 1) * 15
		var s := at - floorf(at)
		var n: PackedFloat32Array = state.samples
		var origin := Vector3(n[a], n[a + 1], n[a + 2]).lerp(Vector3(n[b], n[b + 1], n[b + 2]), s)
		var turn := Quaternion(n[a + 3], n[a + 4], n[a + 5], n[a + 6]).normalized().slerp(
				Quaternion(n[b + 3], n[b + 4], n[b + 5], n[b + 6]).normalized(), s)
		var colour := Color(n[a + 10], n[a + 11], n[a + 12], n[a + 13]).lerp(
				Color(n[b + 10], n[b + 11], n[b + 12], n[b + 13]), s)
		colour *= tint
		colour.a *= float(draws[i][1])
		decal.size = Vector3(n[a + 7], n[a + 8], n[a + 9]).lerp(Vector3(n[b + 7], n[b + 8], n[b + 9]), s)
		decal.transform = Transform3D(Basis(turn), origin)
		decal.visible = colour.a > 0.001
		var tile := clampi(int(n[a + 14]), 0, state.textures.size() - 1)
		var texture: Texture2D = state.textures[tile]
		decal.texture_albedo = texture
		decal.texture_normal = state.normals[tile] if tile < state.normals.size() else null
		decal.texture_orm = state.orms[tile] if tile < state.orms.size() else null
		decal.modulate = colour
		if t.get("glow", false):
			# emission takes no alpha from the modulate: dim its energy instead
			decal.texture_emission = texture
			decal.emission_energy = colour.a
		elif tile < state.emissions.size():
			var levels: Array = t.get("emission", [])
			var level := 1.0
			if not levels.is_empty():
				level = lerpf(float(levels[mini(int(at), levels.size() - 1)]),
						float(levels[mini(int(at) + 1, levels.size() - 1)]), s)
			decal.texture_emission = state.emissions[tile]
			decal.emission_energy = level * colour.a


# ---- sound --------------------------------------------------------------------

## Whether a looping sound spans a whole loop: it then keeps one voice through
## the seam, and its file's own loop, not the lap, sets what repeats.
func _sound_runs_through(t: Dictionary, loop_start: float, loop_end: float) -> bool:
	return t.get("loop", false) and loop_end > loop_start and float(t.start) <= loop_start + 0.0001 \
			and float(t.end) >= loop_end - 0.0001


func _apply_sound(state: Dictionary, fading: bool, u: float, head: float) -> void:
	if state.stream == null:
		return
	var t: Dictionary = state.t
	var live := _playing and sounds and not Engine.is_editor_hint()
	var through := fading and _sound_runs_through(t, _fade_head, _fade_end)
	var on := live and _contains(t, _time)
	var head_on := live and fading and not through and _contains(t, head)
	# equal-power gains keep the loudness through a crossfade
	_drive_sound(state, 0, on, _time, cos(u * PI * 0.5) if fading and not through else 1.0)
	if head_on or state.voices.size() > 1:
		_drive_sound(state, 1, head_on, head, sin(u * PI * 0.5))


func _drive_sound(state: Dictionary, index: int, on: bool, time: float, gain: float) -> void:
	if not on and state.voices.size() <= index:
		return
	var voice := _sound_voice(state, index)
	var node: AudioStreamPlayer3D = voice.nodes[0]
	if not on:
		if voice.on:
			node.stop()
		voice.on = false
		voice.ended = false
		return
	var t: Dictionary = state.t
	var local := time - float(t.start)
	var n: PackedFloat32Array = state.samples
	var volume := gain * tint.a
	if not n.is_empty():
		var at := clampf(local * _fps, 0.0, float(n.size() - 1))
		volume *= lerpf(n[int(at)], n[mini(int(at) + 1, n.size() - 1)], at - floorf(at))
	node.volume_db = linear_to_db(maxf(volume, 0.00001))
	if not voice.on:
		voice.on = true
		voice.ended = false
		node.play(maxf(0.0, local * node.pitch_scale))
	elif not node.playing and not voice.ended:
		voice.ended = true	# played to its end; not started again this lap


func _swap_sound_voices(state: Dictionary) -> void:
	if state.voices.size() < 2:
		return
	var ending: Dictionary = state.voices[0]
	(ending.nodes[0] as AudioStreamPlayer3D).stop()
	ending.on = false
	ending.ended = false
	state.voices[0] = state.voices[1]
	state.voices[1] = ending


## Stops the voices, except those of sounds that run through the loop from
## keep_start to keep_end.
func _stop_sounds(keep_start := 0.0, keep_end := -1.0) -> void:
	for state in _tracks:
		if state.t.type != "sound":
			continue
		var keep: bool = keep_end > keep_start and _sound_runs_through(state.t, keep_start, keep_end)
		for i in state.voices.size():
			if keep and i == 0:
				continue
			var voice: Dictionary = state.voices[i]
			(voice.nodes[0] as AudioStreamPlayer3D).stop()
			voice.on = false
			voice.ended = false
