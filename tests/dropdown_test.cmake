# The inspector's drop-down list, end to end, in the editor offscreen: a list
# longer than the window takes the keyboard (End, Enter), and while it is
# open a key it has no use for (Delete) leaves the effect alone.
# Needs a Vulkan device.

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}/effect")
set(effect "${WORK_DIR}/effect/fire_fountain.fxeffect")
file(COPY_FILE "${SOURCE_DIR}/samples/effects/fire_fountain.fxeffect" "${effect}")
# Forty pictures beside the effect make the texture list longer than the
# window; they sort after the built-in textures, so the last is tex_40.png.
foreach(i RANGE 1 40)
	string(LENGTH "${i}" digits)
	if(digits EQUAL 1)
		set(i "0${i}")
	endif()
	file(WRITE "${WORK_DIR}/effect/tex_${i}.png" "")
endforeach()

file(READ "${effect}" before)
string(REGEX MATCHALL "\"type\":" tracks_before "${before}")
list(LENGTH tracks_before tracks_before)

# At 1440x900 with the first track selected: the wheel scrolls the inspector
# to its end, where the texture field's chevron is at (1418, 540).
set(open "move 1300 500; scroll -30; click 1418 540")
execute_process(
	COMMAND "${FXFORGE}" "${effect}" --headless --mute --no-dialogs --select 0
		--input "${open}; key end; key enter; ${open}; key delete; key esc; key s ctrl"
	RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT code EQUAL 0)
	message(FATAL_ERROR "fxforge failed (${code}):\n${out}\n${err}")
endif()

file(READ "${effect}" after)
string(REGEX MATCHALL "\"type\":" tracks_after "${after}")
list(LENGTH tracks_after tracks_after)
if(NOT tracks_after EQUAL tracks_before)
	message(FATAL_ERROR "Delete with the list open changed the tracks: ${tracks_before} before, ${tracks_after} after")
endif()
string(FIND "${after}" "\"texture\": \"tex_40.png\"" found)
if(found EQUAL -1)
	string(REGEX MATCH "\"texture\": \"[^\"]*\"" texture "${after}")
	message(FATAL_ERROR "End and Enter in the texture list did not choose tex_40.png (first texture now: ${texture}). "
		"Has the inspector's layout moved the texture field? Fit the coordinates in `open` again.\n${out}\n${err}")
endif()
message(STATUS "the texture list chose tex_40.png; ${tracks_after} tracks kept")
