# The inspector's drop-down list, end to end, in the editor offscreen: a list
# longer than the window takes the keyboard (End, Enter); a key held since
# before the list opened chooses nothing when let go, though the system
# repeats it meanwhile, nor does one held on from an earlier list; and while
# the list is open a key it has no use for (Delete) leaves the effect alone,
# as do its repeats once Esc has closed the list.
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

function(run steps)
	execute_process(
		COMMAND "${FXFORGE}" "${effect}" --headless --mute --no-dialogs --select 0 --input "${steps}"
		RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
	if(NOT code EQUAL 0)
		message(FATAL_ERROR "fxforge failed (${code}):\n${out}\n${err}")
	endif()
	# a style sheet or script the library refuses only logs
	if("${out}${err}" MATCHES "\\[(gui|lua)\\]")
		message(FATAL_ERROR "the GUI logged a problem:\n${out}\n${err}")
	endif()
	set(out "${out}\n${err}" PARENT_SCOPE)
endfunction()

# The file as the editor saves it, untouched: what the run below must give
# back, apart from the first track's texture.
run("key s ctrl")
file(READ "${effect}" before)
string(FIND "${before}" "\"texture\": \"smoke\"" first)
if(first EQUAL -1)
	message(FATAL_ERROR "fire_fountain's first track no longer has the smoke texture this test expects")
endif()

# At 1440x900 with the first track selected: the wheel scrolls the inspector
# to its end, where the texture field's chevron is at (1418, 540). The list
# opens over the field, so (1300, 300) is on one of its items.
set(open "move 1300 500; scroll -30; click 1418 540")
# A click there must choose an item; if it chooses nothing, letting go of
# Space there below proves nothing.
run("${open}; click 1300 300; key s ctrl")
file(READ "${effect}" probe)
string(REGEX MATCH "\"texture\": \"[^\"]*\"" probe "${probe}")
if(probe STREQUAL "\"texture\": \"smoke\"")
	message(FATAL_ERROR "a click at (1300, 300) chose no item of the open texture list: "
		"has the list moved? Fit the coordinates in `open` and the held-Space steps again.")
endif()
file(COPY_FILE "${SOURCE_DIR}/samples/effects/fire_fountain.fxeffect" "${effect}")
run("${open}; key end; key enter; keydown space; ${open}; move 1300 300; keyrepeat space; keyup space; key esc; ${open}; keydown enter; key esc; ${open}; move 1300 300; keyrepeat enter; keyup enter; keydown delete; key esc; keyrepeat delete; keyup delete; key s ctrl")

file(READ "${effect}" after)
# A track Delete took with the list open would take its texture too: say so
# first.
string(REGEX MATCHALL "\"type\":" tracks_before "${before}")
string(REGEX MATCHALL "\"type\":" tracks_after "${after}")
list(LENGTH tracks_before tracks_before)
list(LENGTH tracks_after tracks_after)
if(NOT tracks_after EQUAL tracks_before)
	message(FATAL_ERROR "Delete reached the effect and changed the tracks (${tracks_before} before, ${tracks_after} after): "
		"with the list open, as a repeat after Esc, or once a key held from the earlier list closed this one")
endif()
string(FIND "${after}" "\"texture\": \"tex_40.png\"" found)
if(found EQUAL -1)
	string(REGEX MATCH "\"texture\": \"[^\"]*\"" texture "${after}")
	message(FATAL_ERROR "the texture list did not end on tex_40.png (first texture now: ${texture}): "
		"End and Enter chose another item, or letting go of Space, or of Enter held from the list Esc closed, chose the item under the mouse. "
		"Has the inspector's layout moved the texture field? Fit the coordinates in `open` again.\n${out}")
endif()
# Everything else as it was: Delete with the list open removed no track,
# key or event.
string(REPLACE "\"texture\": \"tex_40.png\"" "\"texture\": \"smoke\"" restored "${after}")
if(NOT restored STREQUAL before)
	file(WRITE "${WORK_DIR}/before.fxeffect" "${before}")
	file(WRITE "${WORK_DIR}/after.fxeffect" "${restored}")
	message(FATAL_ERROR "the effect changed beyond the chosen texture (Delete with the list open?): "
		"compare ${WORK_DIR}/before.fxeffect and ${WORK_DIR}/after.fxeffect")
endif()
message(STATUS "the texture list chose tex_40.png; nothing else changed")
