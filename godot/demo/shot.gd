extends SceneTree
## Draws a baked effect at given times into one picture: a contact sheet to
## set beside the one fxplay makes. Run with a window (not --headless):
##
##   godot --path godot --script res://demo/shot.gd -- \
##       effect=res://effects/fireball.fxbaked times=0.5,1,2 out=/tmp/sheet.png \
##       camera=0,1,0,6,35,22 size=480x270 columns=4
##
## `camera` is fxplay's: the target, the distance, yaw and pitch in degrees.
## With play=1 it plays from the first time to each next one instead of
## seeking, so loops and stages are gone through as a game would; the times
## are then seconds played, and next=5,7 calls next_stage() after those frames.
## ground=1 puts a floor at y = 0, for decals to land on.

func _initialize() -> void:
	_run()


func _run() -> void:
	var args := {}
	for arg in OS.get_cmdline_user_args():
		var at := arg.find("=")
		if at > 0:
			args[arg.substr(0, at)] = arg.substr(at + 1)
	var size := Vector2i(480, 270)
	if args.has("size"):
		var wh: PackedStringArray = args.size.split("x")
		size = Vector2i(int(wh[0]), int(wh[1]))
	var times: Array[float] = []
	for text: String in String(args.get("times", "0.5")).split(","):
		times.append(float(text))
	var columns := int(args.get("columns", 4))
	root.size = size
	root.content_scale_mode = Window.CONTENT_SCALE_MODE_DISABLED

	var baked := load(args.get("effect", "")) as FxBakedEffect
	if baked == null:
		push_error("cannot load %s" % args.get("effect", ""))
		quit(1)
		return

	var environment := Environment.new()
	environment.background_mode = Environment.BG_COLOR
	environment.background_color = Color(0.07, 0.075, 0.09)
	environment.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	environment.ambient_light_color = Color.WHITE
	environment.ambient_light_energy = 0.35
	environment.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	var world := WorldEnvironment.new()
	world.environment = environment
	root.add_child(world)
	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-50, 30, 0)
	sun.light_energy = 0.85
	root.add_child(sun)

	var view: PackedFloat64Array = [0, 1, 0, 6, 35, 22]
	if args.has("camera"):
		var parts: PackedStringArray = args.camera.split(",")
		for i in mini(parts.size(), 6):
			view[i] = float(parts[i])
	var target := Vector3(view[0], view[1], view[2])
	var yaw := deg_to_rad(view[4])
	var pitch := deg_to_rad(view[5])
	var camera := Camera3D.new()
	camera.fov = 45.0
	camera.near = 0.05
	camera.far = 500.0
	root.add_child(camera)
	camera.look_at_from_position(
			target + view[3] * Vector3(cos(pitch) * sin(yaw), sin(pitch), cos(pitch) * cos(yaw)), target)
	camera.make_current()

	if args.get("ground", "0") == "1":
		var floor_mesh := MeshInstance3D.new()
		var plane := PlaneMesh.new()
		plane.size = Vector2(20, 20)
		var grey := StandardMaterial3D.new()
		grey.albedo_color = Color(0.25, 0.25, 0.27)
		plane.material = grey
		floor_mesh.mesh = plane
		root.add_child(floor_mesh)

	var fx := FxEffect.new()
	fx.autoplay = false
	fx.sounds = false
	fx.effect = baked
	root.add_child(fx)
	await process_frame	# the tree starts after _initialize: the effect is built then
	if args.has("gamma"):
		fx.glow_gamma = float(args.gamma)
	var fired: Array[String] = []
	fx.event.connect(func(name: String, _payload: String, time: float) -> void: fired.append("%s@%.2f" % [name, time]))
	fx.stage_changed.connect(func(index: int, name: String) -> void: fired.append("stage %d %s" % [index, name]))
	fx.finished.connect(func() -> void: fired.append("finished"))

	var playing: bool = args.get("play", "0") == "1"
	var rows := int(ceil(float(times.size()) / float(columns)))
	var sheet := Image.create(size.x * columns, size.y * rows, false, Image.FORMAT_RGBA8)
	var played := 0.0
	if playing:
		fx.seek(times[0])
		fx.play()
		played = times[0]
	for i in times.size():
		if playing:
			# a fixed step, as a game running at 60 frames a second would take
			while played < times[i] - 0.00001:
				var step := minf(1.0 / 60.0, times[i] - played)
				fx.advance(step)
				played += step
			if str(i) in String(args.get("next", "")).split(","):
				fx.next_stage()
		else:
			fx.seek(times[i])
		fx.set_process(false)
		await process_frame
		await process_frame
		await RenderingServer.frame_post_draw
		var frame := root.get_texture().get_image()
		frame.convert(Image.FORMAT_RGBA8)
		if frame.get_size() != size:
			frame.resize(size.x, size.y)
		sheet.blit_rect(frame, Rect2i(Vector2i.ZERO, size), Vector2i((i % columns) * size.x, (i / columns) * size.y))
	var out: String = args.get("out", "user://sheet.png")
	sheet.save_png(out)
	print("fx-shot ", out, " time=", fx.get_time(), " stage=", fx.get_stage(), " ", fired)
	quit(0)
