extends ResourceFormatLoader
## Loads a .fxbaked file as an FxBakedEffect straight from the file, with no
## import step, so load() and scenes that use a bundle work in a project
## that does not import it (no editor in its pipeline, bundles that arrive
## later). The reading is FxBakedEffect.load_file's, the importer's too.
##
## Not registered by the addon: a game that wants it adds it once, before
## anything loads a bundle, for instance in an autoload:
##
##   ResourceLoader.add_resource_format_loader(preload("res://addons/fxforge/fx_baked_loader.gd").new(), true)
##
## No class_name on purpose: Godot registers a named loader by itself,
## everywhere, editor included, where the importer already reads bundles.

const Baked := preload("fx_baked_effect.gd")


func _get_recognized_extensions() -> PackedStringArray:
	return PackedStringArray(["fxbaked"])


## Only a bundle that is there as a file: an exported game holds only the
## imported copy of a bundle the editor imported, and Godot's import loader
## reads that one.
func _recognize_path(path: String, _type: StringName) -> bool:
	return path.get_extension().to_lower() == "fxbaked" and FileAccess.file_exists(path)


func _handles_type(type: StringName) -> bool:
	return type == &"Resource"


func _get_resource_type(path: String) -> String:
	return "Resource" if path.get_extension().to_lower() == "fxbaked" else ""


func _get_resource_script_class(path: String) -> String:
	return "FxBakedEffect" if path.get_extension().to_lower() == "fxbaked" else ""


## The textures, models and sounds the bundle names, from its manifest alone.
func _get_dependencies(path: String, _add_types: bool) -> PackedStringArray:
	var dependencies := PackedStringArray()
	for file in Baked.named_files(_manifest(path)):
		dependencies.append(path.get_base_dir().path_join(file))
	return dependencies


func _load(path: String, _original_path: String, _use_sub_threads: bool, _cache_mode: int) -> Variant:
	# files the bundle names go through ResourceLoader, so a project's own
	# loaders and Godot's cache see them
	var baked: Resource = Baked.load_file(path)
	return baked if baked != null else ERR_FILE_CORRUPT


## A bundle's manifest, reading the header and the JSON but not the floats.
static func _manifest(path: String) -> Dictionary:
	var file := FileAccess.open(path, FileAccess.READ)
	if file == null:
		return {}
	var header := file.get_buffer(16)
	if Baked.bundle_version(header) != Baked.BUNDLE_VERSION:
		return {}
	var json_size := header.decode_u32(8)
	if 16 + json_size > file.get_length():
		return {}
	var parsed: Variant = JSON.parse_string(file.get_buffer(json_size).get_string_from_utf8())
	return parsed if parsed is Dictionary else {}
