# Draws with no window: the player's still, sheet and video, the editor
# offscreen, and a picture through fxtool. Needs a Vulkan device.

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
set(effect "${SOURCE_DIR}/samples/effects/arcane_burst.fxeffect")

function(run)
	execute_process(COMMAND ${ARGN} RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
	if(NOT code EQUAL 0)
		message(FATAL_ERROR "failed (${code}): ${ARGN}\n${out}\n${err}")
	endif()
	set(out "${out}" PARENT_SCOPE)
endfunction()
function(need_file path min_bytes)
	if(NOT EXISTS "${path}")
		message(FATAL_ERROR "not written: ${path}")
	endif()
	file(SIZE "${path}" bytes)
	if(bytes LESS min_bytes)
		message(FATAL_ERROR "${path} is only ${bytes} bytes")
	endif()
endfunction()

run("${FXPLAY}" "${effect}" --headless --width 320 --height 180 --json
	--screenshot "${WORK_DIR}/still.png" --time 0.7
	--sheet "${WORK_DIR}/sheet.png" --count 4
	--record "${WORK_DIR}/clip.mov" --fps 10 --duration 1)
need_file("${WORK_DIR}/still.png" 1000)
need_file("${WORK_DIR}/sheet.png" 2000)
need_file("${WORK_DIR}/clip.mov" 20000)
foreach(what [["ok": true]] [["headless": true]] [["kind": "video"]] [["frames": 10]] [["sound": true]] [["name": "impact"]])
	string(FIND "${out}" "${what}" at)
	if(at EQUAL -1)
		message(FATAL_ERROR "fxplay's report lacks ${what}:\n${out}")
	endif()
endforeach()

run("${FXFORGE}" "${effect}" --headless --width 800 --height 600 --time 0.6 --screenshot "${WORK_DIR}/editor.png")
need_file("${WORK_DIR}/editor.png" 10000)
run("${FXFORGE}" "${effect}" --headless --width 640 --height 480 --play --frames 6 --fps 12 --record "${WORK_DIR}/frames/")
need_file("${WORK_DIR}/frames/frame_00006.png" 5000)

run("${FXTOOL}" call render_frame "{\"path\": \"${effect}\", \"out\": \"${WORK_DIR}/tool.png\", \"width\": 200, \"height\": 120}")
need_file("${WORK_DIR}/tool.png" 500)

# A ground decal behind a glass mesh stays behind it. The vsd backend draws the
# glass before Renderer3D draws the decals, so this goes wrong easily.
foreach(on true false)
	file(WRITE "${WORK_DIR}/glass_${on}.fxeffect" "{\"format\": \"fxforge.effect\", \"version\": 1, \"duration\": 1, \"nextId\": 3, \"tracks\": [
		{\"id\": 1, \"name\": \"crystal\", \"type\": \"mesh\", \"start\": 0, \"end\": 1, \"blend\": \"alpha\",
		 \"transform\": {\"position\": [0, 1, 0], \"rotation\": [0, 0, 0], \"scale\": [2, 2, 2]},
		 \"data\": {\"model\": \"${SOURCE_DIR}/samples/models/crystal.glb\", \"glass\": 0.7}},
		{\"id\": 2, \"name\": \"mark\", \"type\": \"decal\", \"enabled\": ${on}, \"start\": 0, \"end\": 1, \"blend\": \"alpha\",
		 \"tint\": [1, 0, 0, 1], \"data\": {\"texture\": \"scorch\", \"size\": [8, 1, 8]}}]}")
	run("${FXPLAY}" "${WORK_DIR}/glass_${on}.fxeffect" --headless --width 320 --height 180 --camera "0 0.8 0 6 35 35"
		--time 0.5 --screenshot "${WORK_DIR}/glass_${on}.png")
endforeach()
run("${IMAGE_DIFF}" "${WORK_DIR}/glass_true.png" "${WORK_DIR}/glass_false.png")
if(out LESS 1000)
	message(FATAL_ERROR "the decal is not drawn: ${out} pixels differ")
endif()
# the foot of the middle crystal, in front of the marked ground
run("${IMAGE_DIFF}" "${WORK_DIR}/glass_true.png" "${WORK_DIR}/glass_false.png" 0.45 0.38 0.55 0.52)
if(out GREATER 40)
	message(FATAL_ERROR "the decal is painted over the glass: ${out} pixels differ")
endif()

# Rebuilding the depth after the glass must not paint solid things over the
# decals again: a cutout under the ground, with no grid to hide it.
foreach(glass true false)
	file(WRITE "${WORK_DIR}/cutout_${glass}.fxeffect" "{\"format\": \"fxforge.effect\", \"version\": 1, \"duration\": 1, \"nextId\": 4, \"tracks\": [
		{\"id\": 1, \"name\": \"below\", \"type\": \"mesh\", \"start\": 0, \"end\": 1, \"blend\": \"cutout\",
		 \"transform\": {\"position\": [0, -2.5, 0], \"rotation\": [0, 0, 0], \"scale\": [2, 2, 2]},
		 \"data\": {\"model\": \"${SOURCE_DIR}/samples/models/crystal.glb\"}},
		{\"id\": 2, \"name\": \"pane\", \"type\": \"mesh\", \"enabled\": ${glass}, \"start\": 0, \"end\": 1, \"blend\": \"alpha\",
		 \"transform\": {\"position\": [3, 1, -3], \"rotation\": [0, 0, 0], \"scale\": [0.5, 0.5, 0.5]},
		 \"data\": {\"model\": \"${SOURCE_DIR}/samples/models/crystal.glb\", \"glass\": 0.7}},
		{\"id\": 3, \"name\": \"mark\", \"type\": \"decal\", \"start\": 0, \"end\": 1, \"blend\": \"alpha\",
		 \"tint\": [1, 0, 0, 1], \"data\": {\"texture\": \"scorch\", \"size\": [6, 1, 6]}}]}")
	run("${FXPLAY}" "${WORK_DIR}/cutout_${glass}.fxeffect" --headless --no-grid --width 320 --height 180
		--camera "0 0 0 6 35 45" --time 0.5 --screenshot "${WORK_DIR}/cutout_${glass}.png")
endforeach()
# the middle of the picture, where the marked ground lies over the crystal
run("${IMAGE_DIFF}" "${WORK_DIR}/cutout_true.png" "${WORK_DIR}/cutout_false.png" 0.35 0.35 0.65 0.85)
if(out GREATER 40)
	message(FATAL_ERROR "glass elsewhere changes a decal over a cutout: ${out} pixels differ")
endif()
