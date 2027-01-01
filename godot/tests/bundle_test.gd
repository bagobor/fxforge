extends SceneTree
## Reads every bundle in res://effects with the addon, the way a game would,
## and checks it against its manifest: the format fxtool writes and the one
## the addon reads cannot drift apart unnoticed.
##
##   godot/export_samples.sh
##   godot --headless --path godot --import
##   godot --headless --path godot --script res://tests/bundle_test.gd
##
## The checks of the editor's import are skipped when the project was not
## imported; `-- require_import=1` (CI passes it) fails them instead. Exits 1
## if any check fails. A script error is not a failed check: CI also fails
## the run when the log has one.

# preloaded and not by class name: --script runs before a project that was
# never opened has a list of global names
const Baked := preload("res://addons/fxforge/fx_baked_effect.gd")
const Effect := preload("res://addons/fxforge/fx_effect.gd")
const Loader := preload("res://addons/fxforge/fx_baked_loader.gd")

## A copy of res://effects without Godot's import files, as a mod folder has.
const MODS := "user://bundle_test_mods"
## A bundle there only as its .import, made and removed by _imported_only.
const GHOST := "res://effects/imported_only.fxbaked"

var _failed := 0
var _require_import := OS.get_cmdline_user_args().has("require_import=1")


func _initialize() -> void:
	_run.call_deferred()	# nodes get _ready once the main loop runs


func _run() -> void:
	var bundles := _bundles()
	_check(not bundles.is_empty(), "res://effects has bundles (run godot/export_samples.sh)")
	_remove(MODS)
	_remove_ghost()		# a run that stopped half way leaves it
	_copy_raw("res://effects", MODS)
	for path in bundles:
		_read(path)
		_imported(path)
		_custom_link(path)
		_lazy(path)
		_lazy(MODS.path_join(path.get_file()))
		_play(path)
		_parameters(path)
	_versions(bundles[0] if not bundles.is_empty() else "")
	_damaged_manifests()
	# last: once added, the loader reads bundles in place of the import
	ResourceLoader.add_resource_format_loader(Loader.new(), true)
	for path in bundles:
		_loader(path)
		_loader(MODS.path_join(path.get_file()))
		_deep(path)
	_check(not ResourceLoader.exists("res://effects/not_there.fxbaked"), "a missing bundle is not there")
	_check(Loader.new()._get_resource_type("res://effects/not_there.fxbaked") == "",
			"a missing bundle has no resource type")
	if not bundles.is_empty():
		_loader_errors(bundles[0])
		_imported_only(bundles[0])
	_remove(MODS)
	print("bundle_test: %s" % ("ok" if _failed == 0 else "%d failed" % _failed))
	quit(1 if _failed > 0 else 0)


func _bundles() -> Array[String]:
	var found: Array[String] = []
	for file in DirAccess.get_files_at("res://effects"):
		if file.get_extension() == "fxbaked":
			found.append("res://effects".path_join(file))
	return found


func _check(ok: bool, what: String) -> bool:
	if not ok:
		_failed += 1
		printerr("FAILED: ", what)
	return ok


## Every file each track names, in the order they appear. Found without
## named_files, so that the reader, the loader and named_files itself are
## checked against a list of the test's own.
func _named(baked: Resource) -> Array[String]:
	var names: Array[String] = []
	for track: Dictionary in baked.manifest.tracks:
		for key: String in ["texture", "mesh", "scene", "file"]:
			if track.has(key) and not names.has(track[key]):
				names.append(track[key])
		for list: String in ["textures", "normals", "orms", "emissions"]:
			for file: String in track.get(list, []):
				if not names.has(file):
					names.append(file)
	return names


## The whole bundle, files and all, with the addon's own loading.
func _read(path: String) -> void:
	var baked: Resource = Baked.load_file(path)
	if not _check(baked != null, "%s reads" % path):
		return
	var tracks: Array = baked.manifest.tracks
	_check(baked.particle_data.size() == tracks.size() and baked.floats.size() == tracks.size(),
			"%s has an entry per track" % path)
	var listed := Baked.named_files(baked.manifest)
	var expected := PackedStringArray(_named(baked))
	listed.sort()
	expected.sort()
	_check(listed == expected, "%s: named_files lists every file the tracks name" % path)
	for i in tracks.size():
		var track: Dictionary = tracks[i]
		var what := "%s track %d (%s)" % [path, i, track.type]
		match track.type:
			"particles", "ribbon":
				var data: Texture2D = baked.particle_data[i]
				if _check(data != null, what + " has its frames"):
					_check(data.get_width() == int(track.data.width) and data.get_height() == int(track.data.height),
							what + " frames are the manifest's size")
					var format := data.get_image().get_format()
					_check(format == (Image.FORMAT_RGBAH if track.data.format == "rgbah" else Image.FORMAT_RGBAF),
							what + " frames keep their float format")
					if track.type == "ribbon":
						_check(baked.floats[i].size() == int(track.samples.count) * int(track.samples.stride),
								what + " has a sample per frame")
						_check(track.counts.size() * 2 == data.get_height(), what + " has two counts per row")
			"mesh", "decal", "light":
				_check(baked.floats[i].size() == int(track.samples.count) * int(track.samples.stride),
						what + " has a sample per frame")
			"sound":
				_check(baked.floats[i].size() == int(track.volume.count), what + " has a volume per frame")
	for file in _named(baked):
		_check(baked.files.get(file) != null, "%s links %s" % [path, file])


## Whether the editor imported the bundle; a failed check when it had to.
func _was_imported(path: String) -> bool:
	var imported := ResourceLoader.exists(path)
	if not imported and _require_import:
		_check(false, "%s was imported (require_import=1)" % path)
	return imported


## The editor's import of the same bundle, when the project was imported.
func _imported(path: String) -> void:
	if not _was_imported(path):
		return
	var baked: Resource = load(path)
	if not _check(baked is Baked, "%s imports as an FxBakedEffect" % path):
		return
	_check(baked.manifest.tracks.size() == baked.particle_data.size(), "%s imported has an entry per track" % path)
	for file in _named(baked):
		_check(baked.resource_for(file) != null, "%s imported links %s" % [path, file])


## A game's own loader gets every file, even where FileAccess sees nothing.
func _custom_link(path: String) -> void:
	var asked: Array[String] = []
	var link := func(file: String) -> Resource:
		asked.append(file)
		return Resource.new()
	var baked: Resource = Baked.from_bytes(FileAccess.get_file_as_bytes(path), "res://not/a/folder", link, path)
	if not _check(baked != null, "%s reads with a link of its own" % path):
		return
	var names := _named(baked)
	_check(asked.size() == names.size(), "%s asks the link for each file once" % path)
	for file in names:
		_check(asked.has("res://not/a/folder".path_join(file)), "%s asks the link for %s" % [path, file])


## Read with no files; the player's resource_for loads each on first use,
## through the import or, in a folder never imported, from the file itself.
## lazy pushes an error if it is ever called, which the CI step looks for.
func _lazy(path: String) -> void:
	var baked: Resource = Baked.load_file(path, Baked.lazy)
	if not _check(baked != null, "%s reads lazily" % path):
		return
	_check(baked.files.is_empty(), "%s read lazily links nothing" % path)
	for file in _named(baked):
		_check(baked.resource_for(file) != null, "%s loads %s on first use" % [path, file])
		_check(baked.files.has(file), "%s keeps %s once loaded" % [path, file])


## A player steps through the whole effect.
func _play(path: String) -> void:
	var baked: Resource = Baked.load_file(path)
	if baked == null:
		return
	var fx: Node3D = Effect.new()
	fx.sounds = false
	fx.effect = baked
	root.add_child(fx)
	_check(fx.get_duration() > 0.0, "%s has a length" % path)
	for _step in 40:
		fx.advance(fx.get_duration() / 30.0)
		if fx.get_stage() < fx.get_stage_count() - 1:
			fx.next_stage()
	_check(fx.get_time() > 0.0, "%s plays" % path)
	fx.free()


## What a game can set: held to its range, refused when it is of the other
## kind, and back as saved on request.
func _parameters(path: String) -> void:
	var baked: Resource = Baked.load_file(path)
	if baked == null:
		return
	var fx: Node3D = Effect.new()
	fx.sounds = false
	fx.effect = baked
	root.add_child(fx)
	fx.seek(fx.get_duration() * 0.5)
	_check(not fx.set_parameter("no such parameter", 1.0), "%s: an unknown parameter is refused" % path)
	_check(fx.get_parameter("no such parameter") == null, "%s: an unknown parameter has no value" % path)
	var listed: Array = baked.manifest.get("parameters", [])
	_check(fx.get_parameter_names().size() == listed.size(), "%s: every parameter is named" % path)
	for parameter: Dictionary in listed:
		var what := "%s: parameter %s" % [path, parameter.name]
		var saved: Variant = fx.get_parameter(parameter.name)
		if parameter.type == "color":
			_check(not fx.set_parameter(parameter.name, 1.0), what + " refuses a number")
			_check(fx.set_parameter(parameter.name, Color.RED) and fx.get_parameter(parameter.name) == Color.RED,
					what + " takes a colour")
		else:
			_check(not fx.set_parameter(parameter.name, Color.RED), what + " refuses a colour")
			_check(not fx.set_parameter(parameter.name, NAN), what + " refuses what is no number")
			_check(fx.set_parameter(parameter.name, float(parameter.max) + 1.0)
					and is_equal_approx(fx.get_parameter(parameter.name), parameter.max), what + " is held to its range")
		fx.reset_parameters()
		_check(fx.get_parameter(parameter.name) == saved, what + " goes back as saved")
	fx.free()


## Bundles that are not this addon's: refused, with no half-read effect.
func _versions(path: String) -> void:
	if path == "":
		return
	var bytes := FileAccess.get_file_as_bytes(path)
	_check(Baked.bundle_version(bytes) == Baked.BUNDLE_VERSION, "%s is this addon's version" % path)
	var newer := bytes.duplicate()
	newer.encode_u32(4, Baked.BUNDLE_VERSION + 1)
	_check(Baked.from_bytes(newer, "res://effects") == null, "a newer bundle is refused")
	var older := bytes.duplicate()
	older.encode_u32(4, Baked.BUNDLE_VERSION - 1)
	_check(Baked.from_bytes(older, "res://effects") == null, "an older bundle is refused")
	var short := bytes.slice(0, bytes.size() - 1)
	_check(Baked.from_bytes(short, "res://effects") == null, "a cut short bundle is refused")
	_check(Baked.bundle_version(PackedByteArray([1, 2, 3])) == -1, "a few bytes are not a bundle")
	var other := bytes.duplicate()
	other[0] = 0
	_check(Baked.bundle_version(other) == -1 and Baked.from_bytes(other, "res://effects") == null,
			"another file is not a bundle")


## Copies a folder's files and subfolders, leaving out what Godot's import
## adds beside them.
func _copy_raw(from: String, to: String) -> void:
	DirAccess.make_dir_recursive_absolute(to)
	for file in DirAccess.get_files_at(from):
		if file.get_extension() in ["import", "uid"]:
			continue
		_check(DirAccess.copy_absolute(from.path_join(file), to.path_join(file)) == OK,
				"%s copies to %s" % [from.path_join(file), to])
	for folder in DirAccess.get_directories_at(from):
		_copy_raw(from.path_join(folder), to.path_join(folder))


func _remove(folder: String) -> void:
	if not DirAccess.dir_exists_absolute(folder):
		return
	for sub in DirAccess.get_directories_at(folder):
		_remove(folder.path_join(sub))
	for file in DirAccess.get_files_at(folder):
		DirAccess.remove_absolute(folder.path_join(file))
	DirAccess.remove_absolute(folder)


## load() with the addon's ResourceFormatLoader: no import step. In a folder
## Godot never imported, the bundle's files are its only dependencies.
func _loader(path: String) -> void:
	var baked: Resource = ResourceLoader.load(path, "", ResourceLoader.CACHE_MODE_IGNORE)
	if not _check(baked is Baked, "%s loads with the loader" % path):
		return
	_check(baked.manifest.tracks.size() == baked.particle_data.size(), "%s loaded has an entry per track" % path)
	# with an import too, Godot adds the imported copy's own list
	var dependencies := ResourceLoader.get_dependencies(path)
	# Godot's binding never asks for types: the loader is asked here itself
	var typed := Loader.new()._get_dependencies(path, true)
	var names := _named(baked)
	if not FileAccess.file_exists(path + ".import"):
		_check(dependencies.size() == names.size(), "%s depends on its files alone" % path)
	_check(typed.size() == names.size(), "%s has a typed dependency per file" % path)
	for file in names:
		var full := path.get_base_dir().path_join(file)
		_check(baked.files.get(file) != null, "%s loaded links %s" % [path, file])
		_check(dependencies.has(full), "%s depends on %s" % [path, file])
		var type := ""
		for dependency in typed:
			var parts := dependency.split("::")
			if parts.size() == 2 and parts[0] == full:
				type = parts[1]
		var linked: Resource = baked.files.get(file)
		_check(type != "" and linked != null and ClassDB.is_parent_class(linked.get_class(), type),
				"%s types %s as what it loads as (%s)" % [path, file, type])


## The deep cache modes reach the bundle's files: an imported file comes
## afresh, not as the copy in Godot's cache. Only imported files can show it.
func _deep(path: String) -> void:
	var cached := {}
	for file in Baked.named_files(Loader._manifest(path)):
		var full := path.get_base_dir().path_join(file)
		if FileAccess.file_exists(full + ".import") and ResourceLoader.exists(full):
			cached[file] = load(full)	# held, so it stays in the cache
	if cached.is_empty():
		return
	var reused: Resource = ResourceLoader.load(path, "", ResourceLoader.CACHE_MODE_IGNORE)
	var deep: Resource = ResourceLoader.load(path, "", ResourceLoader.CACHE_MODE_IGNORE_DEEP)
	if not _check(reused is Baked and deep is Baked, "%s loads with and without the deep mode" % path):
		return
	for file: String in cached:
		_check(reused.files.get(file) == cached[file], "%s reuses the cached %s" % [path, file])
		_check(deep.files.get(file) != null and deep.files[file] != cached[file],
				"%s loads %s afresh with CACHE_MODE_IGNORE_DEEP" % [path, file])


## Why the loader could not read a bundle: another version is unrecognized,
## a cut short one is corrupt.
func _loader_errors(path: String) -> void:
	var bytes := FileAccess.get_file_as_bytes(path)
	var newer := bytes.duplicate()
	newer.encode_u32(4, Baked.BUNDLE_VERSION + 1)
	var file := "user://bundle_test_version.fxbaked"
	_write(file, newer)
	_check(Loader.new()._load(file, file, false, ResourceLoader.CACHE_MODE_IGNORE) == ERR_FILE_UNRECOGNIZED,
			"the loader calls a newer bundle unrecognized")
	_write(file, bytes.slice(0, bytes.size() - 1))
	_check(Loader.new()._load(file, file, false, ResourceLoader.CACHE_MODE_IGNORE) == ERR_FILE_CORRUPT,
			"the loader calls a cut short bundle corrupt")
	DirAccess.remove_absolute(file)


## Manifests of the wrong shape name no files and stop nothing.
func _damaged_manifests() -> void:
	_check(Baked.named_files({"tracks": {"a": 1}}).is_empty(), "tracks that are not a list name no files")
	_check(Baked.named_files({"tracks": [1, {"type": "sound", "file": "a.wav"}]}) == PackedStringArray(["a.wav"]),
			"a track that is not a dictionary is passed over")
	for manifest: String in ['{"tracks": {"a": 1}}', '{"tracks": [1]}']:
		var json := manifest.to_utf8_buffer()
		var bytes := "FXGD".to_ascii_buffer()
		bytes.resize(16)
		bytes.encode_u32(4, Baked.BUNDLE_VERSION)
		bytes.encode_u32(8, json.size())
		bytes.encode_u32(12, 0)
		bytes.append_array(json)
		_check(Baked.from_bytes(bytes, "res://effects", Callable(), manifest) == null,
				"a bundle with the manifest %s is refused" % manifest)


func _write(path: String, bytes: PackedByteArray) -> void:
	var file := FileAccess.open(path, FileAccess.WRITE)
	if _check(file != null, "%s can be written" % path):
		file.store_buffer(bytes)


## A bundle an exported game holds only as its imported copy: the loader
## leaves it to Godot's import. Made here from another bundle's .import.
func _imported_only(path: String) -> void:
	if not FileAccess.file_exists(path + ".import") or not ResourceLoader.exists(path):
		return
	var copied := DirAccess.copy_absolute(ProjectSettings.globalize_path(path + ".import"),
			ProjectSettings.globalize_path(GHOST + ".import"))
	if not _check(copied == OK, "%s.import copies to %s.import" % [path, GHOST]):
		return
	var baked: Resource = ResourceLoader.load(GHOST, "", ResourceLoader.CACHE_MODE_IGNORE)
	_remove_ghost()
	_check(baked is Baked, "a bundle there only as its imported copy loads through the import")


func _remove_ghost() -> void:
	if FileAccess.file_exists(GHOST + ".import"):
		DirAccess.remove_absolute(ProjectSettings.globalize_path(GHOST + ".import"))
