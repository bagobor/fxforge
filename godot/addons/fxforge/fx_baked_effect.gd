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
const BUNDLE_VERSION := 1

## What the effect is made of: tracks, stages, loops and events.
@export var manifest: Dictionary = {}
## The folder the bundle was imported from; files it names are beside it.
@export var base_dir := ""
## One entry per track: the texture holding a particle track's frames, or null.
@export var particle_data: Array = []
## One entry per track: a mesh track's motion and tint, a sound's volume, or empty.
@export var floats: Array = []
## The textures, scenes and sounds the tracks name, by the name they use.
@export var files: Dictionary = {}


## The texture, scene or sound a track names.
func resource_for(file: String) -> Resource:
	var found: Resource = files.get(file)
	if found == null and base_dir != "" and ResourceLoader.exists(base_dir.path_join(file)):
		found = load(base_dir.path_join(file))
	return found


## Reads a .fxbaked file into a new FxBakedEffect, with no editor and no
## import step. Null, with an error printed, when the file cannot be read.
## [br][br]
## [param link] loads a file the bundle names (a texture, a model, a sound):
## it gets the file's path and returns its Resource, or null. Leave it out
## and each file comes from Godot's own import when it has one, else straight
## from the file: PNG, JPEG and WebP pictures, WAV, MP3 and Ogg sounds, glTF
## models.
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
	if bytes.size() < 16 or bytes.slice(0, 4).get_string_from_ascii() != "FXGD":
		push_error("FX Forge: %s is not a baked effect" % name)
		return null
	var json_size := bytes.decode_u32(8)
	var block_size := bytes.decode_u32(12)
	if bytes.decode_u32(4) != BUNDLE_VERSION or 16 + json_size + block_size > bytes.size():
		push_error("FX Forge: %s is damaged, or from another version of fxtool" % name)
		return null
	var parsed: Variant = JSON.parse_string(bytes.slice(16, 16 + json_size).get_string_from_utf8())
	if not parsed is Dictionary or not parsed.has("tracks"):
		push_error("FX Forge: %s has a damaged manifest" % name)
		return null
	var block := bytes.slice(16 + json_size, 16 + json_size + block_size)
	if not link.is_valid():
		link = load_linked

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
				for key: String in ["texture", "mesh"]:
					if track.has(key):
						baked._link(track[key], link)
			"mesh":
				numbers = _floats(block, track.samples, int(track.samples.stride))
				baked._link(track.scene, link)
			"sound":
				numbers = _floats(block, track.volume, 1)
				baked._link(track.file, link)
		baked.particle_data.append(data)
		baked.floats.append(numbers)
	return baked


## Loads a file a bundle names: through Godot's import when the file has
## one, else from the file itself.
static func load_linked(path: String) -> Resource:
	if ResourceLoader.exists(path):
		# a .import beside a file the project never imported names nothing
		# loadable: the file itself is read below then
		var imported: Resource = load(path)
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


func _link(file: String, link: Callable) -> void:
	if files.has(file):
		return
	var path := base_dir.path_join(file)
	# an exported game holds only the imported copy, not the file itself
	if not FileAccess.file_exists(path) and not ResourceLoader.exists(path):
		push_warning("FX Forge: %s is missing" % path)
		return
	var linked: Resource = link.call(path)
	if linked != null:
		files[file] = linked
	else:
		push_warning("FX Forge: %s could not be loaded" % path)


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
