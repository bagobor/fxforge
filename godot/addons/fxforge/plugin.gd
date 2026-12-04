@tool
extends EditorPlugin
## Registers the importer for .fxbaked files. The FxEffect node and the
## FxBakedEffect resource are global classes and need no registering.

var _importer: EditorImportPlugin


func _enter_tree() -> void:
	_importer = preload("fx_import.gd").new()
	add_import_plugin(_importer)


func _exit_tree() -> void:
	if _importer != null:
		remove_import_plugin(_importer)
		_importer = null
