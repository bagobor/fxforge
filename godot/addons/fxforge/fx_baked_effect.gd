@tool
class_name FxBakedEffect
extends Resource
## An effect baked by FX Forge, as the importer stores it. Play it with an
## FxEffect node.
##
## The editor's importer makes one from a .fxbaked file. A game that gets its
## files some other way (a project never opened in the editor, a download, a
## mod folder) makes one itself with [method load_file].

## The bundle format this script reads.
const BUNDLE_VERSION := 2

## What the effect is made of: tracks, stages, loops and events.
@export var manifest: Dictionary = {}
## The folder the bundle was imported from; files it names are beside it.
@export var base_dir := ""
## One entry per track: the texture holding a particle or ribbon track's
## frames, or null.
@export var particle_data: Array = []
## One entry per track: a mesh, decal, ribbon or light track's samples, a
## sound's volume, or empty.
@export var floats: Array = []
## The textures, scenes and sounds the tracks name, by the name they use.
@export var files: Dictionary = {}


## Files resource_for found nothing for, so it tries and warns once each.
var _missed: Dictionary = {}


## The texture, scene or sound a track names. A file the bundle was read
## without (see [method lazy]) is loaded here the first time, as
## [method load_linked] loads it, and kept.
func resource_for(file: String) -> Resource:
	var found: Resource = files.get(file)
	if found != null or file == "" or base_dir == "" or _missed.has(file):
		return found
	var path := base_dir.path_join(file)
	# a folder Godot never imported (user://, a download) has only the raw file
	if ResourceLoader.exists(path) or FileAccess.file_exists(path):
		found = load_linked(path)
	if found != null:
		files[file] = found
	else:
		_missed[file] = true
		push_warning("FX Forge: %s %s" % [path, _missing_or_unread(path)])
	return found


## Reads a .fxbaked file into a new FxBakedEffect, with no editor and no
## import step. Null, with an error printed, when the file cannot be read.
## [br][br]
## [param link] loads a file the bundle names (a texture, a model, a sound):
## it gets the file's path and returns its Resource, or null. Leave it out
## and each file comes from Godot's own import when it has one, else straight
## from the file: PNG, JPEG and WebP pictures, WAV, MP3 and Ogg sounds, glTF
## models. Pass [method lazy] to load none of them now.
static func load_file(path: String, link: Callable = Callable()) -> FxBakedEffect:
	if not FileAccess.file_exists(path):
		push_error("FX Forge: %s is missing" % path)
		return null
	return from_bytes(FileAccess.get_file_as_bytes(path), path.get_base_dir(), link, path)


## The same from a file's bytes. [param base_dir] is the folder the bundle's
## textures, models and sounds are in; [param name] only names the bundle in
## errors.
static func from_bytes(bytes: PackedByteArray, base_dir: String, link: Callable = Callable(),
		name: String = "the bundle") -> FxBakedEffect:
	var version := bundle_version(bytes)
	if version < 0:
		push_error("FX Forge: %s is not a baked effect" % name)
		return null
	if version > BUNDLE_VERSION:
		push_error("FX Forge: %s is bundle version %d, from a newer fxtool; this addon reads version %d: update the addon"
				% [name, version, BUNDLE_VERSION])
		return null
	if version < BUNDLE_VERSION:
		push_error("FX Forge: %s is bundle version %d, from an older fxtool; this addon reads version %d: export the effect again"
				% [name, version, BUNDLE_VERSION])
		return null
	var json_size := bytes.decode_u32(8)
	var block_size := bytes.decode_u32(12)
	if 16 + json_size + block_size > bytes.size():
		push_error("FX Forge: %s is damaged" % name)
		return null
	var parsed: Variant = JSON.parse_string(bytes.slice(16, 16 + json_size).get_string_from_utf8())
	if not parsed is Dictionary or not parsed.get("tracks") is Array \
			or parsed.tracks.any(func(track: Variant) -> bool: return not track is Dictionary):
		push_error("FX Forge: %s has a damaged manifest" % name)
		return null
	var block := bytes.slice(16 + json_size, 16 + json_size + block_size)
	# a link of the game's own finds files where FileAccess may not see them
	# (a pack, a virtual file system): only the default one is checked first
	var checked := not link.is_valid()
	if checked:
		link = load_linked
	elif link == lazy:
		link = Callable()

	# new() and not FxBakedEffect.new(): a project the editor never opened
	# has no list of global names yet
	var baked: FxBakedEffect = new()
	baked.manifest = parsed
	baked.base_dir = base_dir
	for track: Dictionary in parsed.tracks:
		var data: Texture2D = null
		var numbers := PackedFloat32Array()
		match track.get("type", ""):
			"particles":
				if track.has("data"):
					data = _data_texture(track.data, block)
			"ribbon":
				data = _data_texture(track.data, block)
				numbers = _floats(block, track.samples, int(track.samples.stride))
			"mesh", "decal", "light":
				numbers = _floats(block, track.samples, int(track.samples.stride))
			"sound":
				numbers = _floats(block, track.volume, 1)
		baked.particle_data.append(data)
		baked.floats.append(numbers)
	for file in named_files(parsed):
		baked._link(file, link, checked)
	return baked


## The textures, models and sounds a bundle's manifest names, each once, as
## paths relative to the bundle's folder.
static func named_files(manifest: Dictionary) -> PackedStringArray:
	return PackedStringArray(named_file_types(manifest).keys())


## The same files, in the same order, each with the class it loads as:
## Texture2D, PackedScene or AudioStream. A damaged manifest names none.
static func named_file_types(manifest: Dictionary) -> Dictionary:
	var types := {}
	var tracks: Variant = manifest.get("tracks", [])
	if not tracks is Array:
		return types
	for track: Variant in tracks:
		if not track is Dictionary:
			continue
		var keys := {}
		match track.get("type", ""):
			"particles":
				keys = {"texture": "Texture2D", "mesh": "PackedScene"}
			"mesh":
				keys = {"scene": "PackedScene"}
			"ribbon":
				keys = {"texture": "Texture2D"}
			"sound":
				keys = {"file": "AudioStream"}
		for key: String in keys:
			var file: Variant = track.get(key, "")
			if file is String and file != "" and not types.has(file):
				types[file] = keys[key]
		if track.get("type", "") != "decal":
			continue
		# a decal has a picture for each atlas tile it shows, and as many of each map
		for list: String in ["textures", "normals", "orms", "emissions"]:
			var tiles: Variant = track.get(list, [])
			if tiles is Array:
				for file: Variant in tiles:
					if file is String and file != "" and not types.has(file):
						types[file] = "Texture2D"
	return types


## The version of the bundle in [param bytes], or -1 when they are not a
## bundle. A game can compare it with [constant BUNDLE_VERSION] to say which
## side is out of date.
static func bundle_version(bytes: PackedByteArray) -> int:
	if bytes.size() < 16 or bytes.slice(0, 4).get_string_from_ascii() != "FXGD":
		return -1
	return bytes.decode_u32(4)


## Pass as the [param link] of [method load_file] or [method from_bytes] to
## load none of the files a bundle names when reading it: [method resource_for]
## loads each, the way the default link would, when an [FxEffect] is given the
## effect and builds its tracks. Reading is quicker; that assignment may stall
## while files load.
static func lazy(path: String) -> Resource:
	# from_bytes recognises this function and never calls it; reaching here
	# means it stopped recognising it (the CI step fails on this message)
	push_error("FX Forge: lazy was called as a link for %s" % path)
	return null


## Loads a file a bundle names: through Godot's import when the file has
## one, else from the file itself. [param cache_mode] is the
## [enum ResourceLoader.CacheMode] the import is loaded with; a file read
## straight from disk is always read afresh.
static func load_linked(path: String, cache_mode: int = ResourceLoader.CACHE_MODE_REUSE) -> Resource:
	if ResourceLoader.exists(path):
		# a .import beside a file the project never imported names nothing
		# loadable: the file itself is read below then
		var imported: Resource = ResourceLoader.load(path, "", cache_mode)
		if imported != null:
			return imported
	match path.get_extension().to_lower():
		"png", "jpg", "jpeg", "webp":
			var image := Image.load_from_file(path)
			if image == null:
				return null
			image.generate_mipmaps()	# the shaders sample with mipmaps
			return ImageTexture.create_from_image(image)
		"wav":
			return AudioStreamWAV.load_from_file(path)
		"mp3":
			return AudioStreamMP3.load_from_file(path)
		"ogg":
			return AudioStreamOggVorbis.load_from_file(path)
		"glb", "gltf":
			var document := GLTFDocument.new()
			var state := GLTFState.new()
			if document.append_from_file(path, state) != OK:
				return null
			var root := document.generate_scene(state)
			if root == null:
				return null
			_own(root, root)
			var scene := PackedScene.new()
			var packed := scene.pack(root)
			root.free()
			return scene if packed == OK else null
	return null


func _link(file: String, link: Callable, checked: bool) -> void:
	if files.has(file) or _missed.has(file) or not link.is_valid():
		return
	var path := base_dir.path_join(file)
	# an exported game holds only the imported copy, not the file itself
	if checked and not FileAccess.file_exists(path) and not ResourceLoader.exists(path):
		_missed[file] = true
		push_warning("FX Forge: %s is missing" % path)
		return
	var linked: Resource = link.call(path)
	if linked != null:
		files[file] = linked
	else:
		# the link had its say: resource_for does not try again
		_missed[file] = true
		push_warning("FX Forge: %s %s" % [path, _missing_or_unread(path)])


## How to say a file could not be had: absent, or present but unreadable.
static func _missing_or_unread(path: String) -> String:
	if FileAccess.file_exists(path) or ResourceLoader.exists(path):
		return "could not be loaded"
	return "is missing"


## A scene keeps only the nodes its root owns.
static func _own(node: Node, root: Node) -> void:
	for child in node.get_children():
		child.owner = root
		_own(child, root)


## A particle track's frames, kept exactly: no compression, filtering or mipmaps.
static func _data_texture(data: Dictionary, block: PackedByteArray) -> Texture2D:
	var width := int(data.width)
	var height := int(data.height)
	var half: bool = data.format == "rgbah"
	var offset := int(data.offset)
	var size := width * height * (8 if half else 16)
	if width <= 0 or height <= 0 or offset + size > block.size():
		return null
	var image := Image.create_from_data(width, height, false,
			Image.FORMAT_RGBAH if half else Image.FORMAT_RGBAF, block.slice(offset, offset + size))
	return ImageTexture.create_from_image(image)


static func _floats(block: PackedByteArray, where: Dictionary, stride: int) -> PackedFloat32Array:
	var offset := int(where.offset)
	var size := int(where.count) * stride * 4
	if offset + size > block.size():
		return PackedFloat32Array()
	return block.slice(offset, offset + size).to_float32_array()
