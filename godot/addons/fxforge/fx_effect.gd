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
const _RIBBON_SHADER := preload("fx_ribbon.gdshader")
const _MAX_LIGHTS := 16	# that the shaders add up
const _LIGHT_FALLOFF := 2.75	# a scene light fades with this power of the distance
const _LIGHT_STRENGTH := 0.4	# how bright FX Forge brightness 1 is a metre away
const _BLENDS: Array[String] = ["alpha", "additive", "premultiplied", "multiply", "screen", "subtract", "cutout"]
const _ORIENTS: Array[String] = ["camera", "velocity", "horizontal", "vertical"]
const _SHADINGS: Array[String] = ["unlit", "lit", "rim"]
const _BLEND_MODES: Array[String] = ["blend_mix", "blend_add", "blend_premul_alpha", "blend_mul",
		"blend_premul_alpha", "blend_sub", "blend_mix"]

## The baked effect: a .fxbaked file.
@export var effect: _BAKED:
	set(value):
		if value != effect:
			_values.clear()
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
## come out too dim; lower values lift them. The Compatibility renderer blends
## as FX Forge does and needs no such power.
@export_range(1.0, 2.2, 0.01) var glow_gamma := 1.8
## How strongly the effect's light tracks light the scene around it, through
## Godot lights without shadows. 0 leaves the scene alone; the effect's own lit
## tracks are lit by them either way.
@export_range(0.0, 4.0, 0.01, "or_greater") var light_energy := 1.0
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
# A looping effect with no crossfade has gone round: ribbons that run through
# its end have the lap before behind them.
var _lapped := false
var _values: Dictionary = {}	# parameters the game has set, by name
var _lights_image: Image
var _lights_texture: ImageTexture	# null with no light track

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
	_lapped = false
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
		_lapped = true
	var region := _region_at(_time)
	if region != region_before:
		_enter_region(region, _time)
	elif region >= 0:
		_region_time += delta
	_note_stage()
	_apply()


# ---- parameters ---------------------------------------------------------------

## The names of the parameters a game can set: those made in FX Forge that
## drive something this node works out as it plays.
func get_parameter_names() -> PackedStringArray:
	var names := PackedStringArray()
	for parameter: Dictionary in _parameters():
		names.append(String(parameter.name))
	return names


## Sets a parameter for this node alone, while it plays or before: a number, or
## a [Color] for a colour. A number is held to the parameter's range. Returns
## false, and changes nothing, when the effect has no such parameter or the
## value is of the other kind. Assigning another effect forgets the values.
func set_parameter(parameter_name: String, value: Variant) -> bool:
	var parameter := _parameter(parameter_name)
	if parameter.is_empty():
		return false
	if parameter.type == "color":
		if not value is Color:
			return false
		_values[parameter_name] = value
	else:
		if not (value is float or value is int) or not is_finite(value):
			return false
		_values[parameter_name] = clampf(float(value), minf(parameter.min, parameter.max), maxf(parameter.min, parameter.max))
	_drive_tracks()
	_apply()
	return true


## A parameter's value now: the one set, or the one saved in the effect. Null
## when there is no such parameter.
func get_parameter(parameter_name: String) -> Variant:
	var parameter := _parameter(parameter_name)
	return null if parameter.is_empty() else _parameter_value(parameter)


## Goes back to the values saved in the effect.
func reset_parameters() -> void:
	_values.clear()
	_drive_tracks()
	_apply()


func _parameters() -> Array:
	return effect.manifest.get("parameters", []) if effect != null else []


func _parameter(parameter_name: String) -> Dictionary:
	for parameter: Dictionary in _parameters():
		if String(parameter.name) == parameter_name:
			return parameter
	return {}


func _parameter_value(parameter: Dictionary) -> Variant:
	if _values.has(parameter.name):
		return _values[parameter.name]
	if parameter.type == "color":
		return Color(parameter.color[0], parameter.color[1], parameter.color[2])
	return float(parameter.value)


## Works out what the parameters make of each track (applyParameters in
## src/core/parameters.cpp). Most slots are a factor on the baked numbers,
## which leave the parameter out; a width and an emissive are the value itself.
func _drive_tracks() -> void:
	var by_id: Dictionary = {}
	for state in _tracks:
		var t: Dictionary = state.t
		state.live = {"tint": Color.WHITE, "scale": 1.0, "size": 1.0, "intensity": 1.0, "range": 1.0, "volume": 1.0,
				"width": float(t.get("width", 1.0)), "emissive": float(t.get("emissive", 0.0))}
		by_id[int(t.get("id", -1))] = state.live
	for parameter: Dictionary in _parameters():
		var value: Variant = _parameter_value(parameter)
		var share := 1.0
		if parameter.type != "color":
			var span := float(parameter.max) - float(parameter.min)
			if span > 0.0:
				share = clampf((float(value) - float(parameter.min)) / span, 0.0, 1.0)
		for link: Dictionary in parameter.links:
			var live: Variant = by_id.get(int(link.track))
			if live == null or not live.has(link.slot):
				continue
			var now: Variant = live[link.slot]
			var by: Variant = Color(value.r, value.g, value.b) if parameter.type == "color" \
					else lerpf(float(link.from), float(link.to), share)
			match link.mode:
				"replace":
					now = by
				"add":
					now += by
				_:
					now *= by
			live[link.slot] = now if now is Color else maxf(now, 0.0)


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
	if tracks.any(func(t: Dictionary) -> bool: return t.get("type", "") == "light"):
		_lights_image = Image.create_empty(_MAX_LIGHTS, 3, false, Image.FORMAT_RGBAF)
		_lights_texture = ImageTexture.create_from_image(_lights_image)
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
			"ribbon":
				_build_ribbon(state)
			"light":
				_build_light(state)
		_tracks.append(state)
	_drive_tracks()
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
	_lights_image = null
	_lights_texture = null
	_playing = false
	_fade_active = false
	_lapped = false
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
	# only what is lit adds up the effect's lights
	var lights := _lights_texture != null and (template == _MESH_SHADER or shading == 1)
	var key := "%s/%d/%d/%s/%s" % [template.resource_path, blend, shading, solid, lights]
	if _shaders.has(key):
		return _shaders[key]
	var modes: Array[String] = [_BLEND_MODES[blend], "unshaded", "cull_disabled", "shadows_disabled"]
	var defines := "#define FX_LIGHTS\n" if lights else ""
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


## The power a blend mode's colours are raised to on the way out, or 0 for the
## Compatibility renderer, which blends display colours as FX Forge does.
func _gamma_for(blend: int) -> float:
	if RenderingServer.get_current_rendering_method() == "gl_compatibility":
		return 0.0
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
			material.set_shader_parameter("fx_lights", _lights_texture)
			material.set_shader_parameter("fx_blend", blend)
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
					# a glow over a mesh is a second mesh a hair outside it, and
					# Godot's simplified ones poke through each other
					instance.lod_bias = 128.0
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
						material.set_shader_parameter("fx_lights", _lights_texture)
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
			"ribbon":
				_apply_ribbon(state, fading, u, head)
	if _lights_texture != null:
		_apply_lights(fading, u, head)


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
			var colour: Color = tint * state.live.tint
			material.set_shader_parameter("fx_tint", Vector4(colour.r, colour.g, colour.b, colour.a))
			material.set_shader_parameter("fx_size", state.live["size"])
			material.set_shader_parameter("fx_emissive", state.live.emissive)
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
		colour *= tint * state.live.tint
		colour.a *= float(draws[i][1])
		var root: Node3D = voice.nodes[0]
		root.transform = Transform3D(Basis(turn) * Basis.from_scale(size * float(state.live.scale)), origin)
		root.visible = colour.a > 0.001 or state.blend == 6
		if voice.player != null:
			(voice.player as AnimationPlayer).seek(clampf(local, 0.0, voice.length), true)
		var glass := float(t.get("glass", 0.0))
		var emissive := float(state.live.emissive)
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
		colour *= tint * state.live.tint
		colour.a *= float(draws[i][1])
		decal.size = Vector3(n[a + 7], n[a + 8], n[a + 9]).lerp(Vector3(n[b + 7], n[b + 8], n[b + 9]), s) * float(state.live.scale)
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


# ---- ribbons ------------------------------------------------------------------

func _build_ribbon(state: Dictionary) -> void:
	var t: Dictionary = state.t
	state.data = effect.particle_data[state.slot] if state.slot < effect.particle_data.size() else null
	state.samples = effect.floats[state.slot] if state.slot < effect.floats.size() else PackedFloat32Array()
	state.count = int(t.samples.count) if t.has("samples") else 0
	state.mesh = null
	var segments := int(t.get("points", 0)) - 1
	if segments < 1 or state.data == null or state.count <= 0:
		return
	# a quad for each two neighbouring points; the shader puts them in place
	var corners := PackedVector3Array()
	var indices := PackedInt32Array()
	for i in segments:
		for corner: Vector2 in [Vector2(0, -1), Vector2(1, -1), Vector2(1, 1), Vector2(0, 1)]:
			corners.append(Vector3(i, corner.x, corner.y))
		for k: int in [0, 1, 2, 0, 2, 3]:
			indices.append(i * 4 + k)
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = corners
	arrays[Mesh.ARRAY_INDEX] = indices
	var mesh := ArrayMesh.new()
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	state.mesh = mesh
	# over the trail: a row of colours, and one of widths and erosions
	var curves: Array = t.curves
	@warning_ignore("integer_division")
	var steps := curves.size() / 6
	var picture := Image.create_empty(steps, 2, false, Image.FORMAT_RGBAH)
	for k in steps:
		picture.set_pixel(k, 0, Color(curves[k * 6], curves[k * 6 + 1], curves[k * 6 + 2], curves[k * 6 + 3]))
		picture.set_pixel(k, 1, Color(curves[k * 6 + 4], curves[k * 6 + 5], 0.0, 1.0))
	state.curves = ImageTexture.create_from_image(picture)


func _ribbon_voice(state: Dictionary, index: int) -> Dictionary:
	while state.voices.size() <= index:
		var t: Dictionary = state.t
		var blend := maxi(0, _BLENDS.find(t.get("blend", "alpha")))
		var material := ShaderMaterial.new()
		material.shader = _shader(_RIBBON_SHADER, blend, 0, false)
		var texture := effect.resource_for(t.get("texture", "")) as Texture2D
		material.set_shader_parameter("fx_tex", texture if texture != null else _white_texture())
		material.set_shader_parameter("fx_data", state.data)
		material.set_shader_parameter("fx_curves", state.curves)
		material.set_shader_parameter("fx_blend", blend)
		material.set_shader_parameter("fx_soft_edge", float(t.softEdge))
		material.set_shader_parameter("fx_span", float(t.span))
		material.set_shader_parameter("fx_trail", float(t.trail))
		material.set_shader_parameter("fx_blade", bool(t.blade))
		material.set_shader_parameter("fx_metres", bool(t.metres))
		material.set_shader_parameter("fx_tiling", float(t.tiling))
		var node := MeshInstance3D.new()
		node.mesh = state.mesh
		node.material_override = material
		node.custom_aabb = _effect_aabb()
		node.sorting_offset = float(state.slot) * 0.002
		node.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
		node.visible = false
		add_child(node, false, Node.INTERNAL_MODE_BACK)
		state.voices.append({"nodes": [node], "materials": [material]})
	return state.voices[index]


## A ribbon track's colour and how far its texture has scrolled at an effect
## time.
func _ribbon_sample(state: Dictionary, time: float) -> Array:
	var at := clampf((time - float(state.t.start)) * _fps, 0.0, float(state.count - 1))
	var a := int(at) * 5
	var b := mini(int(at) + 1, state.count - 1) * 5
	var s := at - floorf(at)
	var n: PackedFloat32Array = state.samples
	return [Color(n[a], n[a + 1], n[a + 2], n[a + 3]).lerp(Color(n[b], n[b + 1], n[b + 2], n[b + 3]), s),
			lerpf(n[a + 4], n[b + 4], s)]


func _apply_ribbon(state: Dictionary, fading: bool, u: float, head: float) -> void:
	var t: Dictionary = state.t
	if state.mesh == null:
		return
	# Where playback is in the recording: a clip played through, or a loop's
	# first laps and then one lap repeated.
	var clip: Dictionary = t.linear
	var lap: Dictionary = {}
	var frame := _time * _fps
	if _region >= 0:
		clip = t.regions[_region].intro
		lap = t.regions[_region].loop
		frame = _region_time * _fps
		# A lap is seldom a whole number of frames, so laps are counted in
		# seconds. Behind particles they count from the first lap kept, as the
		# particles' own do.
		var region: Dictionary = _regions[_region]
		var from := float(region.loopStart) if t.follows else float(clip.rows) / _fps
		if _region_time >= from:
			frame = from * _fps + (_region_time - from) / maxf(0.0001, float(region.period)) * float(lap.frames)
	elif _lapped and t.has("laps"):
		clip = t.laps

	# Up to two at once: [colour, scroll, lap].
	var draws: Array = []
	var on := _contains(t, _time)
	var head_on := fading and _contains(t, head)
	if on:
		var now := _ribbon_sample(state, _time)
		now[0].a *= 1.0 - u if fading else 1.0
		draws.append([now[0], now[1], 0])
	if head_on:
		var next := _ribbon_sample(state, head)
		next[0].a *= u
		if t.follows and on:
			# the laps' particles share the ribbon, as they share the emitter
			draws[0][0].a += next[0].a
		else:
			draws.append([next[0], next[1], 0 if t.follows else 1])
	for i in maxi(draws.size(), state.voices.size()):
		# the next frame, whose path reaches further; the last one where the
		# ribbon is gone by the next
		var upcoming := ceili(frame - 0.001)
		var which := -1
		var back := 0.0
		if i < draws.size():
			for f: int in [upcoming, floori(frame)]:
				var row := _ribbon_row(clip, lap, f)
				var ahead := (float(f) - frame) / _fps
				if lap.is_empty():
					ahead = (float(mini(f, int(clip.rows) - 1)) - frame) / _fps
				var side: int = draws[i][2]
				if not t.follows:
					# The row may be on the other side of a crossfade's end:
					# there the lap that faded in is the only one.
					var two := int(t.counts[row * 2 + 1]) > 1
					if fading and not two and _time + ahead >= _fade_end - 0.6 / _fps:
						if side == 0:
							continue
						side = 0
					elif two and not fading and _region >= 0:
						side = 1
				if int(t.counts[row * 2 + side]) > 1:
					which = row
					back = ahead
					draws[i][2] = side
					break
		if which < 0:
			if i < state.voices.size():
				(state.voices[i].nodes[0] as Node3D).visible = false
			continue
		var voice := _ribbon_voice(state, i)
		var colour: Color = draws[i][0] * tint * state.live.tint
		(voice.nodes[0] as Node3D).visible = colour.a > 0.001
		var material: ShaderMaterial = voice.materials[0]
		material.set_shader_parameter("fx_row", which)
		material.set_shader_parameter("fx_back", back)
		material.set_shader_parameter("fx_lap", float(draws[i][2]))
		material.set_shader_parameter("fx_width", float(state.live.width) * float(state.live.scale))
		material.set_shader_parameter("fx_scroll", fposmod(draws[i][1], 1.0))
		material.set_shader_parameter("fx_tint", Vector4(colour.r, colour.g, colour.b, colour.a))
		material.set_shader_parameter("fx_gamma", _gamma_for(maxi(0, _BLENDS.find(t.get("blend", "alpha")))))


## The recording's row for a frame: of a clip that ends, or that goes on into
## a lap repeated.
func _ribbon_row(clip: Dictionary, lap: Dictionary, frame: int) -> int:
	var rows := int(clip.rows)
	if lap.is_empty() or frame < rows:
		return int(clip.row) + clampi(frame, 0, rows - 1)
	return int(lap.row) + (frame - rows) % int(lap.rows)


# ---- lights -------------------------------------------------------------------

func _build_light(state: Dictionary) -> void:
	var t: Dictionary = state.t
	state.samples = effect.floats[state.slot] if state.slot < effect.floats.size() else PackedFloat32Array()
	state.count = int(t.samples.count) if t.has("samples") else 0


## A Godot light for the scene around the effect.
func _light_voice(state: Dictionary, index: int) -> Dictionary:
	while state.voices.size() <= index:
		var node: Light3D
		if state.t.spot:
			var spot := SpotLight3D.new()
			var cone := deg_to_rad(float(state.t.cone))
			spot.spot_angle = float(state.t.cone)
			spot.spot_attenuation = _LIGHT_FALLOFF
			# Godot's edge is a power of the way in from the cone's: half as
			# bright where FX Forge's fade is half way
			var middle := cone * (1.0 - float(state.t.softness) * 0.49)
			var inside := (1.0 - cos(middle)) / maxf(1.0 - cos(cone), 0.000001)
			spot.spot_angle_attenuation = clampf(log(0.5) / log(clampf(1.0 - inside, 0.0001, 0.9999)), 0.01, 16.0)
			node = spot
		else:
			var omni := OmniLight3D.new()
			omni.omni_attenuation = _LIGHT_FALLOFF
			node = omni
		node.shadow_enabled = false
		node.visible = false
		add_child(node, false, Node.INTERNAL_MODE_BACK)
		state.voices.append({"nodes": [node]})
	return state.voices[index]


## Puts the light tracks where they are now: in the texture the effect's own
## lit tracks read, and as Godot lights for everything else.
func _apply_lights(fading: bool, u: float, head: float) -> void:
	var place := global_transform if is_inside_tree() else transform
	var size := place.basis.x.length()
	var shining: Array[Dictionary] = []
	for state in _tracks:
		if state.t.type != "light" or state.count <= 0:
			continue
		var t: Dictionary = state.t
		var draws: Array = []	# [time, weight]
		if _contains(t, _time):
			draws.append([_time, 1.0 - u if fading else 1.0])
		if fading and _contains(t, head):
			draws.append([head, u])
		for i in maxi(draws.size(), state.voices.size()):
			if i >= draws.size():
				(state.voices[i].nodes[0] as Light3D).visible = false
				continue
			var at := clampf((float(draws[i][0]) - float(t.start)) * _fps, 0.0, float(state.count - 1))
			var a := int(at) * 10
			var b := mini(int(at) + 1, state.count - 1) * 10
			var s := at - floorf(at)
			var n: PackedFloat32Array = state.samples
			var colour := Vector3(n[a + 7], n[a + 8], n[a + 9]).lerp(Vector3(n[b + 7], n[b + 8], n[b + 9]), s)
			var by: Color = tint * state.live.tint
			colour *= Vector3(by.r, by.g, by.b) * (by.a * float(draws[i][1]) * float(state.live.intensity))
			var dir := place.basis * Vector3(n[a + 3], n[a + 4], n[a + 5]).lerp(Vector3(n[b + 3], n[b + 4], n[b + 5]), s)
			var light := {
				"pos": place * Vector3(n[a], n[a + 1], n[a + 2]).lerp(Vector3(n[b], n[b + 1], n[b + 2]), s),
				"dir": dir.normalized() if dir.length() > 0.000001 else Vector3.DOWN,
				"range": lerpf(n[a + 6], n[b + 6], s) * float(state.live.range) * float(state.live.scale) * size,
				"colour": colour,
				"sum": colour.x + colour.y + colour.z,
				"peak": maxf(colour.x, maxf(colour.y, colour.z)),
				"spot": t.spot, "cone": deg_to_rad(float(t.cone)), "softness": float(t.softness),
			}
			_light_scene(state, i, light, size)
			if light.peak > 0.0 and light.range > 0.0:
				shining.append(light)
	shining.sort_custom(func(a: Dictionary, b: Dictionary) -> bool: return a.sum > b.sum)
	var texels := PackedFloat32Array()
	texels.resize(_MAX_LIGHTS * 3 * 4)
	for i in mini(shining.size(), _MAX_LIGHTS):
		var light := shining[i]
		var outer := cos(light.cone) if light.spot else -3.0
		var inner := maxf(cos(light.cone * (1.0 - light.softness * 0.98)), outer + 0.0001) if light.spot else -2.0
		var rows: Array[Vector4] = [
			Vector4(light.pos.x, light.pos.y, light.pos.z, light.range),
			Vector4(light.colour.x, light.colour.y, light.colour.z, inner),
			Vector4(light.dir.x * size, light.dir.y * size, light.dir.z * size, outer),
		]
		for row in 3:
			for k in 4:
				texels[(row * _MAX_LIGHTS + i) * 4 + k] = rows[row][k]
	_lights_image.set_data(_MAX_LIGHTS, 3, false, Image.FORMAT_RGBAF, texels.to_byte_array())
	_lights_texture.update(_lights_image)


## The Godot light for one of them. FX Forge's brightness is a display value
## that halves a metre from the lamp; Godot's is light, given for a metre away,
## and shows brighter far off and at a slant. The two constants are the closest
## fit over a floor under a lamp 0.4 to 2 m up.
func _light_scene(state: Dictionary, index: int, light: Dictionary, size: float) -> void:
	var shows: bool = light_energy > 0.0 and light.peak > 0.001 and light.range > 0.0
	if not shows and state.voices.size() <= index:
		return
	var node: Light3D = _light_voice(state, index).nodes[0]
	node.visible = shows
	if not shows:
		return
	node.light_color = Color(light.colour.x / light.peak, light.colour.y / light.peak, light.colour.z / light.peak)
	node.light_energy = pow(light.peak * _LIGHT_STRENGTH, 2.2) * pow(size, _LIGHT_FALLOFF) * light_energy
	var up := Vector3.UP if absf(light.dir.y) < 0.99 else Vector3.RIGHT
	node.global_transform = Transform3D(Basis.looking_at(light.dir, up), light.pos)
	if light.spot:
		(node as SpotLight3D).spot_range = light.range
	else:
		(node as OmniLight3D).omni_range = light.range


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
	var volume: float = gain * tint.a * state.live.volume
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
