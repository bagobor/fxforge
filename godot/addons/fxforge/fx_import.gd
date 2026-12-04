@tool
extends EditorImportPlugin
## Turns a .fxbaked bundle into an FxBakedEffect: the manifest as a
## Dictionary, each particle track's frames as a float texture, and links to
## the textures, models and sounds exported beside it.

const BakedEffect := preload("fx_baked_effect.gd")
const BUNDLE_VERSION := 1


func _get_importer_name() -> String:
	return "fxforge.baked"


func _get_visible_name() -> String:
	return "FX Forge Baked Effect"


func _get_recognized_extensions() -> PackedStringArray:
	return PackedStringArray(["fxbaked"])


func _get_save_extension() -> String:
	return "res"


func _get_resource_type() -> String:
	return "Resource"


func _get_preset_count() -> int:
	return 1


func _get_preset_name(_preset_index: int) -> String:
	return "Default"


func _get_import_options(_path: String, _preset_index: int) -> Array[Dictionary]:
	return []


func _get_option_visibility(_path: String, _option_name: StringName, _options: Dictionary) -> bool:
	return true


func _get_priority() -> float:
	return 1.0


func _get_format_version() -> int:
	return 1


## After textures, sounds and scenes, which the bundle links to.
func _get_import_order() -> int:
	return 200


func _can_import_threaded() -> bool:
	return false


func _import(source_file: String, save_path: String, _options: Dictionary,
		_platform_variants: Array[String], _gen_files: Array[String]) -> Error:
	var bytes := FileAccess.get_file_as_bytes(source_file)
	if bytes.size() < 16 or bytes.slice(0, 4).get_string_from_ascii() != "FXGD":
		push_error("%s is not a baked effect" % source_file)
		return ERR_FILE_UNRECOGNIZED
	var json_size := bytes.decode_u32(8)
	var block_size := bytes.decode_u32(12)
	if bytes.decode_u32(4) != BUNDLE_VERSION or 16 + json_size + block_size > bytes.size():
		push_error("%s is damaged, or from another version of fxtool" % source_file)
		return ERR_FILE_CORRUPT
	var manifest: Variant = JSON.parse_string(bytes.slice(16, 16 + json_size).get_string_from_utf8())
	if not manifest is Dictionary or not manifest.has("tracks"):
		push_error("%s has a damaged manifest" % source_file)
		return ERR_PARSE_ERROR
	var block := bytes.slice(16 + json_size, 16 + json_size + block_size)

	var baked := BakedEffect.new()
	baked.manifest = manifest
	baked.base_dir = source_file.get_base_dir()
	for track: Dictionary in manifest.tracks:
		var data: Texture2D = null
		var numbers := PackedFloat32Array()
		match track.get("type", ""):
			"particles":
				if track.has("data"):
					data = _data_texture(track.data, block)
				for key: String in ["texture", "mesh"]:
					if track.has(key):
						_link(baked, track[key])
			"mesh":
				numbers = _floats(block, track.samples, int(track.samples.stride))
				_link(baked, track.scene)
			"sound":
				numbers = _floats(block, track.volume, 1)
				_link(baked, track.file)
		baked.particle_data.append(data)
		baked.floats.append(numbers)
	return ResourceSaver.save(baked, "%s.%s" % [save_path, _get_save_extension()], ResourceSaver.FLAG_COMPRESS)


## A particle track's frames, kept exactly: no compression, filtering or mipmaps.
func _data_texture(data: Dictionary, block: PackedByteArray) -> Texture2D:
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


func _floats(block: PackedByteArray, where: Dictionary, stride: int) -> PackedFloat32Array:
	var offset := int(where.offset)
	var size := int(where.count) * stride * 4
	if offset + size > block.size():
		return PackedFloat32Array()
	return block.slice(offset, offset + size).to_float32_array()


## Keeps a link to a file exported beside the bundle, importing it first if
## Godot has not got to it yet.
func _link(baked: Resource, file: String) -> void:
	if baked.files.has(file):
		return
	var path: String = baked.base_dir.path_join(file)
	if not FileAccess.file_exists(path):
		push_warning("FX Forge: %s is missing" % path)
		return
	append_import_external_resource(path)
	var linked: Resource = load(path)
	if linked != null:
		baked.files[file] = linked
