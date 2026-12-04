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
