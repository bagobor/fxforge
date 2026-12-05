@tool
extends EditorImportPlugin
## Imports a .fxbaked bundle as an FxBakedEffect: the manifest as a
## Dictionary, each particle track's frames as a float texture, and links to
## the textures, models and sounds exported beside it. FxBakedEffect.load_file
## does the reading.

const BakedEffect := preload("fx_baked_effect.gd")
## What this importer stores. Raise it when that changes and the bundle
## format does not.
const IMPORTER_VERSION := 1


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


## A new bundle version or a new importer imports every bundle again.
func _get_format_version() -> int:
	return BakedEffect.BUNDLE_VERSION * 1000 + IMPORTER_VERSION


## After textures, sounds and scenes, which the bundle links to.
func _get_import_order() -> int:
	return 200


func _can_import_threaded() -> bool:
	return false


func _import(source_file: String, save_path: String, _options: Dictionary,
		_platform_variants: Array[String], _gen_files: Array[String]) -> Error:
	# the reading is FxBakedEffect's, shared with games that load a bundle
	# themselves; only the linking differs here
	var baked: Resource = BakedEffect.load_file(source_file, _linked)
	if baked == null:
		return ERR_FILE_CORRUPT
	return ResourceSaver.save(baked, "%s.%s" % [save_path, _get_save_extension()], ResourceSaver.FLAG_COMPRESS)


## A file exported beside the bundle, imported first if Godot has not got to
## it yet.
func _linked(path: String) -> Resource:
	if not FileAccess.file_exists(path):
		return null
	append_import_external_resource(path)
	return load(path)
