@tool
class_name FxBakedEffect
extends Resource
## An effect baked by FX Forge, as the importer stores it. Play it with an
## FxEffect node.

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
