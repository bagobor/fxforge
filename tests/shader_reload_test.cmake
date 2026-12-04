# The editor's shader hot reload, end to end: it starts on a copy of fx.slang,
# a scripted edit makes the particles red and the next frame shows them; a
# syntax error leaves the picture as it was and puts the error on screen.
# Needs a Vulkan device and a build with FXFORGE_HOT_RELOAD.

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}/shaders")
set(shader "${WORK_DIR}/shaders/fx.slang")
file(READ "${SOURCE_DIR}/src/render/shaders/fx.slang" original)
file(WRITE "${shader}" "${original}")

# Every sprite red: the line that colours them, and red after it.
set(line "    float4 c = t * i.color;\n")
string(FIND "${original}" "${line}" at)
if(at EQUAL -1)
	message(FATAL_ERROR "fx.slang no longer has the line this test edits: ${line}")
endif()
string(REPLACE "${line}" "${line}    c.rgb = float3(1.0, 0.0, 0.0) * c.a;\n" red "${original}")
file(WRITE "${WORK_DIR}/red.slang" "${red}")
file(WRITE "${WORK_DIR}/broken.slang" "${red}\nfloat4 broken(\n")

set(effect "${SOURCE_DIR}/samples/effects/fire_fountain.fxeffect")
execute_process(
	COMMAND "${FXFORGE}" "${effect}" --headless --mute --width 800 --height 500 --time 0.8
		--shader-dir "${WORK_DIR}/shaders"
		--input "shot ${WORK_DIR}/before.png; copy ${WORK_DIR}/red.slang ${shader}; reload; wait 2; shot ${WORK_DIR}/red.png; copy ${WORK_DIR}/broken.slang ${shader}; reload; wait 2; shot ${WORK_DIR}/broken.png"
	RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT code EQUAL 0)
	message(FATAL_ERROR "fxforge failed (${code}):\n${out}\n${err}")
endif()

function(diff a b out_var)
	execute_process(COMMAND "${IMAGE_DIFF}" "${WORK_DIR}/${a}.png" "${WORK_DIR}/${b}.png" ${ARGN}
		RESULT_VARIABLE code OUTPUT_VARIABLE n ERROR_VARIABLE err OUTPUT_STRIP_TRAILING_WHITESPACE)
	if(NOT code EQUAL 0)
		message(FATAL_ERROR "image_diff ${a} ${b}: ${err}")
	endif()
	set(${out_var} ${n} PARENT_SCOPE)
endfunction()

# The viewport is the top left of the window; its middle, away from the fps
# counter at its top and the problems listed at its bottom.
set(middle 0.1 0.2 0.5 0.44)
# The box is fitted to data/editor/layout.xml at 800x500; the checks below
# say so when a layout change moves the particles out or the problems in.
diff(before red changed ${middle})
diff(before red changed_all)
if(changed LESS 500)
	message(FATAL_ERROR "the red shader changed only ${changed} pixels in the box (${changed_all} in all):\n${out}\n${err}")
endif()
math(EXPR outside "${changed_all} - ${changed}")
if(outside GREATER changed)
	message(FATAL_ERROR "the red particles are mostly outside the box (${changed} in, ${outside} out): "
		"has the editor layout changed? Fit `middle` to the viewport again.")
endif()
diff(red broken same ${middle})
if(NOT same EQUAL 0)
	message(FATAL_ERROR "the broken shader changed ${same} pixels in the box: the old pipelines should draw on, "
		"or the viewport's problems list has moved into the box (a layout change?)")
endif()
foreach(what "Shaders reloaded" "fx.slang did not compile")
	string(FIND "${out}${err}" "${what}" found)
	if(found EQUAL -1)
		message(FATAL_ERROR "the editor did not say \"${what}\":\n${out}\n${err}")
	endif()
endforeach()
# The error is drawn too: the broken frame differs from the red one outside
# the middle, where the viewport lists problems.
diff(red broken shown)
if(shown LESS 50)
	message(FATAL_ERROR "no error on screen (${shown} pixels changed)")
endif()
message(STATUS "red: ${changed} pixels changed; broken: ${same} in the middle, ${shown} in all")
