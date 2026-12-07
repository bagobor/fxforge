# Undo steps, end to end, in the editor offscreen. The editor compares the
# effect with its last snapshot only after input (and once a second), so each
# keyed edit must still land as its own step: two Deletes and one undo leave
# one track gone, one Delete and one undo leave all of them, and a redo after
# that takes the track again.
# Needs a Vulkan device.

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
set(source "${SOURCE_DIR}/samples/effects/fire_fountain.fxeffect")
set(effect "${WORK_DIR}/fire_fountain.fxeffect")

file(READ "${source}" original)
string(REGEX MATCHALL "\"type\":" tracks "${original}")
list(LENGTH tracks tracks)
if(tracks LESS 3)
	message(FATAL_ERROR "fire_fountain has ${tracks} tracks; this test deletes two and needs one left")
endif()

# Runs the steps on a fresh copy, saves, and checks how many tracks are left.
function(expect what steps want)
	file(COPY_FILE "${source}" "${effect}")
	execute_process(
		COMMAND "${FXFORGE}" "${effect}" --headless --mute --no-dialogs --select 0 --input "${steps}; key s ctrl; wait 3"
		RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
	if(NOT code EQUAL 0)
		message(FATAL_ERROR "fxforge failed (${code}) on \"${what}\":\n${out}\n${err}")
	endif()
	file(READ "${effect}" saved)
	string(REGEX MATCHALL "\"type\":" left "${saved}")
	list(LENGTH left left)
	if(NOT left EQUAL want)
		message(FATAL_ERROR "${what}: ${left} tracks left, want ${want} of ${tracks}")
	endif()
	message(STATUS "${what}: ${left} of ${tracks} tracks")
endfunction()

math(EXPR one_gone "${tracks} - 1")
expect("delete" "key delete; wait 3" ${one_gone})
expect("delete, delete, undo" "key delete; wait 3; key delete; wait 3; key z ctrl; wait 3" ${one_gone})
expect("delete, undo" "key delete; wait 3; key z ctrl; wait 3" ${tracks})
expect("delete, undo, redo" "key delete; wait 3; key z ctrl; wait 3; key z ctrl shift; wait 3" ${one_gone})
# hovering between edits adds no step of its own
expect("delete, hover, delete, undo"
	"key delete; wait 3; move 400 300; move 600 500; move 800 400; wait 3; key delete; wait 3; key z ctrl; wait 3" ${one_gone})
