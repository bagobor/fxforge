extends Node3D
## Plays every baked effect found in res://effects, one at a time.
##
## Left/Right: another effect. Space: play again. N: leave a looping stage.
## P: pause. Drag: orbit. Wheel: zoom.

const EFFECTS_DIR := "res://effects"

var _files: PackedStringArray = []
var _index := 0
var _fx: FxEffect
var _floor: MeshInstance3D
var _log: Array[String] = []
var _yaw := deg_to_rad(35.0)
var _pitch := deg_to_rad(22.0)
var _distance := 7.0
var _target := Vector3(0, 1, 0)

@onready var _camera: Camera3D = $Camera3D
@onready var _label: Label = $Label


func _ready() -> void:
	# decals need something to land on
	var plane := PlaneMesh.new()
	plane.size = Vector2(20, 20)
	var grey := StandardMaterial3D.new()
	grey.albedo_color = Color(0.16, 0.16, 0.18)
	plane.material = grey
	_floor = MeshInstance3D.new()
	_floor.mesh = plane
	add_child(_floor)
	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-50, 30, 0)
	add_child(sun)
	for file in ResourceLoader.list_directory(EFFECTS_DIR):
		if file.ends_with(".fxbaked"):
			_files.append(file)
	if _files.is_empty():
		_label.text = "No effects in %s.\nRun godot/export_samples.sh, then open the project again." % EFFECTS_DIR
		return
	_show(0)


func _show(index: int) -> void:
	_index = posmod(index, _files.size())
	if _fx != null:
		_fx.queue_free()
	_log.clear()
	_fx = FxEffect.new()
	_fx.effect = load(EFFECTS_DIR.path_join(_files[_index]))
	_fx.event.connect(func(event_name: String, payload: String, _time: float) -> void:
		_note("event %s %s" % [event_name, payload]))
	_fx.stage_changed.connect(func(_stage: int, stage_name: String) -> void: _note("stage %s" % stage_name))
	_fx.finished.connect(func() -> void: _note("finished"))
	add_child(_fx)
	# only under effects that have decals: the others look best on their own
	_floor.visible = _fx.effect.manifest.get("tracks", []).any(
			func(track: Dictionary) -> bool: return track.get("type", "") == "decal")
	# frame it by the box the bake measured
	var box: Array = _fx.effect.manifest.get("aabb", [-1, 0, -1, 1, 2, 1])
	var low := Vector3(box[0], box[1], box[2])
	var high := Vector3(box[3], box[4], box[5])
	_target = (low + high) * 0.5
	_distance = maxf(2.0, (high - low).length() * 1.1)


func _note(text: String) -> void:
	_log.append(text)
	if _log.size() > 6:
		_log.pop_front()


func _process(_delta: float) -> void:
	_camera.look_at_from_position(
			_target + _distance * Vector3(cos(_pitch) * sin(_yaw), sin(_pitch), cos(_pitch) * cos(_yaw)), _target)
	if _fx == null:
		return
	var stage := _fx.get_stage()
	_label.text = "%s  (%d of %d)\n%.2f / %.2f s%s\n\n%s\n\nLeft/Right effect   Space again   N next stage   P pause" % [
			_files[_index], _index + 1, _files.size(), _fx.get_time(), _fx.get_duration(),
			"   stage: " + _fx.get_stage_name(stage) if stage >= 0 else "", "\n".join(_log)]


func _unhandled_input(input: InputEvent) -> void:
	var drag := input as InputEventMouseMotion
	if drag != null and drag.button_mask & MOUSE_BUTTON_MASK_LEFT:
		_yaw -= drag.relative.x * 0.01
		_pitch = clampf(_pitch + drag.relative.y * 0.01, -1.4, 1.4)
	var button := input as InputEventMouseButton
	if button != null and button.pressed:
		if button.button_index == MOUSE_BUTTON_WHEEL_UP:
			_distance *= 0.9
		elif button.button_index == MOUSE_BUTTON_WHEEL_DOWN:
			_distance *= 1.1
	var key := input as InputEventKey
	if key == null or not key.pressed or key.echo or _fx == null:
		return
	match key.keycode:
		KEY_RIGHT:
			_show(_index + 1)
		KEY_LEFT:
			_show(_index - 1)
		KEY_SPACE:
			_fx.seek(0.0)
			_fx.play()
		KEY_N:
			_fx.next_stage()
		KEY_P:
			if _fx.is_playing():
				_fx.pause()
			else:
				_fx.play()
