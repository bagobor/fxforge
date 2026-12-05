extends ResourceFormatLoader
## Loads a .fxbaked file as an FxBakedEffect straight from the file, with no
## import step, so load() and scenes that use a bundle work in a project
## that does not import it (no editor in its pipeline, bundles that arrive
## later). The reading is FxBakedEffect.load_file's, the importer's too.
##
## Not registered by the addon: a game that wants it adds it once, before
## anything loads a bundle, for instance in the _init of the first autoload,
## a script and not a scene:
##
##   ResourceLoader.add_resource_format_loader(preload("res://addons/fxforge/fx_baked_loader.gd").new(), true)
##
## A bundle that script preloads, that an earlier autoload uses, or that an
## autoload scene holds (it loads before its script runs) is read before the
## loader is there.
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
	return _is_bundle(path)


func _handles_type(type: StringName) -> bool:
	return type == &"Resource"


# Godot asks the type of every loader in turn, without _recognize_path:
# the same test keeps a missing bundle from getting one
func _get_resource_type(path: String) -> String:
	return "Resource" if _is_bundle(path) else ""


func _get_resource_script_class(path: String) -> String:
	return "FxBakedEffect" if _is_bundle(path) else ""


## The textures, models and sounds the bundle names, from its manifest alone;
## with [param add_types], each as path::Type, as Godot's own loaders give it.
func _get_dependencies(path: String, add_types: bool) -> PackedStringArray:
	var dependencies := PackedStringArray()
	var types := Baked.named_file_types(_manifest(path))
	for file: String in types:
		var dependency := path.get_base_dir().path_join(file)
		dependencies.append(dependency + "::" + types[file] if add_types else dependency)
	return dependencies


func _load(path: String, _original_path: String, _use_sub_threads: bool, cache_mode: int) -> Variant:
	# files the bundle names go through ResourceLoader, so a project's own
	# loaders and Godot's cache see them; the deep modes reach them too
	var link := Callable()
	if cache_mode == ResourceLoader.CACHE_MODE_IGNORE_DEEP or cache_mode == ResourceLoader.CACHE_MODE_REPLACE_DEEP:
		link = _deep_link.bind(cache_mode)
	var baked: Resource = Baked.load_file(path, link)
	if baked != null:
		return baked
	# load_file has said why; a bundle of another version is not a damaged one
	return ERR_FILE_UNRECOGNIZED if _version(path) != Baked.BUNDLE_VERSION else ERR_FILE_CORRUPT


static func _is_bundle(path: String) -> bool:
	return path.get_extension().to_lower() == "fxbaked" and FileAccess.file_exists(path)


## The default link with a deep cache mode. A link of the game's own is not
## checked for absent files, so this one does it, for the same warning.
static func _deep_link(path: String, cache_mode: int) -> Resource:
	if not FileAccess.file_exists(path) and not ResourceLoader.exists(path):
		return null
	return Baked.load_linked(path, cache_mode)


## The bundle version in the file's header, or -1.
static func _version(path: String) -> int:
	var file := FileAccess.open(path, FileAccess.READ)
	return Baked.bundle_version(file.get_buffer(16)) if file != null else -1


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
