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
	set(err "${err}" PARENT_SCOPE)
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

# Each surface map of a decal, and its depth, changes the picture, in both
# renderers. Without them the decal is the plain one.
set(maps "${SOURCE_DIR}/samples/textures")
set(plain "\"lit\": true")
set(relief "${plain}, \"reliefMap\": \"${maps}/molten_relief.png\"")
set(deep "${relief}, \"depth\": 0.4")
set(surface "${plain}, \"surfaceMap\": \"${maps}/molten_surface.png\", \"roughness\": 0.3")
set(glow "${plain}, \"glowMap\": \"${maps}/molten_glow.png\"")
foreach(renderer vsd classic)
	foreach(look plain relief deep surface glow)
		file(WRITE "${WORK_DIR}/maps_${look}.fxeffect" "{\"format\": \"fxforge.effect\", \"version\": 1, \"duration\": 1, \"nextId\": 2, \"tracks\": [
			{\"id\": 1, \"name\": \"mark\", \"type\": \"decal\", \"start\": 0, \"end\": 1, \"blend\": \"alpha\",
			 \"data\": {\"texture\": \"${maps}/molten.png\", \"size\": [4, 1, 4], ${${look}}}}]}")
		run("${FXPLAY}" "${WORK_DIR}/maps_${look}.fxeffect" --headless --renderer ${renderer} --width 320 --height 180
			--camera "0 0 0 5 35 35" --time 0.5 --screenshot "${WORK_DIR}/maps_${look}.png")
	endforeach()
	foreach(pair "plain relief" "relief deep" "plain surface" "plain glow")
		separate_arguments(pair)
		list(GET pair 0 before)
		list(GET pair 1 after)
		run("${IMAGE_DIFF}" "${WORK_DIR}/maps_${before}.png" "${WORK_DIR}/maps_${after}.png")
		if(out LESS 500)
			message(FATAL_ERROR "${renderer}: a decal looks the same with ${after}: ${out} pixels differ")
		endif()
	endforeach()
endforeach()

# Empty pictures, for decals that cover their whole tile.
foreach(size 4 256)
	run("${FXPLAY}" "${WORK_DIR}/glass_false.fxeffect" --headless --no-grid --width ${size} --height ${size}
		--camera "0 500 0 1 0 -80" --time 0.5 --screenshot "${WORK_DIR}/flat_${size}.png")
endforeach()

# A decal reads its maps to their own borders, however small its picture is.
foreach(size 4 256)
	file(WRITE "${WORK_DIR}/size_${size}.fxeffect" "{\"format\": \"fxforge.effect\", \"version\": 1, \"duration\": 1, \"nextId\": 2, \"tracks\": [
		{\"id\": 1, \"name\": \"mark\", \"type\": \"decal\", \"start\": 0, \"end\": 1, \"blend\": \"alpha\",
		 \"data\": {\"texture\": \"${WORK_DIR}/flat_${size}.png\", \"size\": [4, 1, 4], ${relief}, \"depth\": 0.2,
			\"surfaceMap\": \"${maps}/molten_surface.png\", \"glowMap\": \"${maps}/molten_glow.png\"}}]}")
	run("${FXPLAY}" "${WORK_DIR}/size_${size}.fxeffect" --headless --width 320 --height 180
		--camera "0 0 0 5 35 35" --time 0.5 --screenshot "${WORK_DIR}/size_${size}.png")
endforeach()
run("${IMAGE_DIFF}" "${WORK_DIR}/size_4.png" "${WORK_DIR}/size_256.png")
if(out GREATER 200)
	message(FATAL_ERROR "a small picture changes how a decal's maps lie: ${out} pixels differ")
endif()

# Where the view leaves the tile under the surface, the decal ends: it does not
# draw its border out. "dot" is clear, so deep, all around its border.
foreach(on true false)
	file(WRITE "${WORK_DIR}/border_${on}.fxeffect" "{\"format\": \"fxforge.effect\", \"version\": 1, \"duration\": 1, \"nextId\": 2, \"tracks\": [
		{\"id\": 1, \"name\": \"mark\", \"type\": \"decal\", \"enabled\": ${on}, \"start\": 0, \"end\": 1, \"blend\": \"alpha\",
		 \"tint\": [1, 0, 0, 1],
		 \"data\": {\"texture\": \"dot\", \"size\": [4, 1, 4], \"reliefMap\": \"dot\", \"depth\": 0.4,
			\"glowMap\": \"${WORK_DIR}/flat_256.png\", \"glow\": 8}}]}")
	run("${FXPLAY}" "${WORK_DIR}/border_${on}.fxeffect" --headless --width 320 --height 180
		--camera "0 0 0 5 0 20" --time 0.5 --screenshot "${WORK_DIR}/border_${on}.png")
endforeach()

run("${IMAGE_DIFF}" "${WORK_DIR}/border_true.png" "${WORK_DIR}/border_false.png")
if(out LESS 1000)
	message(FATAL_ERROR "the deep decal is not drawn: ${out} pixels differ")
endif()
# the far edge of its tile
run("${IMAGE_DIFF}" "${WORK_DIR}/border_true.png" "${WORK_DIR}/border_false.png" 0.45 0.385 0.55 0.43)
if(out GREATER 20)
	message(FATAL_ERROR "a deep decal draws its border out: ${out} pixels differ")
endif()

# More combinations of maps than the renderer keeps descriptor sets for: 16 new
# ones a frame, and the last frame still has all of its decals.
set(names dot spark smoke ring star shard puffs)
set(tracks "")
set(id 0)
foreach(frame RANGE 19)
	math(EXPR from "${frame} * 50 - 20")
	math(EXPR to "${from} + 50")
	if(from LESS 0)
		set(from 0)
	endif()
	foreach(k RANGE 15)
		math(EXPR a "${id} % 7")
		math(EXPR b "${id} / 7 % 7")
		math(EXPR c "${id} / 49 % 7")
		list(GET names ${a} a)
		list(GET names ${b} b)
		list(GET names ${c} c)
		math(EXPR id "${id} + 1")
		math(EXPR x "${k} % 4 * 2 - 3")
		math(EXPR z "${k} / 4 * 2 - 3")
		string(APPEND tracks "{\"id\": ${id}, \"name\": \"mark ${id}\", \"type\": \"decal\", \"start\": ${from}e-3, \"end\": ${to}e-3, \"blend\": \"alpha\",
			\"transform\": {\"position\": [${x}, 0, ${z}], \"rotation\": [0, 0, 0], \"scale\": [1, 1, 1]},
			\"data\": {\"texture\": \"scorch\", \"size\": [2, 1, 2], \"lit\": true, \"reliefMap\": \"${a}\", \"surfaceMap\": \"${b}\", \"glowMap\": \"${c}\", \"glow\": 0.3}},")
	endforeach()
endforeach()
string(REGEX REPLACE ",$" "" tracks "${tracks}")
math(EXPR id "${id} + 1")
file(WRITE "${WORK_DIR}/combinations.fxeffect" "{\"format\": \"fxforge.effect\", \"version\": 1, \"duration\": 1, \"nextId\": ${id}, \"tracks\": [${tracks}]}")
run("${FXPLAY}" "${WORK_DIR}/combinations.fxeffect" --headless --width 320 --height 180 --camera "0 0 0 7 0 45"
	--time 0.95 --screenshot "${WORK_DIR}/combinations.png" --record "${WORK_DIR}/combinations/" --fps 20 --duration 1)
file(GLOB frames "${WORK_DIR}/combinations/*.png")
list(SORT frames)
list(GET frames -1 last)
run("${FXPLAY}" "${WORK_DIR}/combinations.fxeffect" --headless --width 320 --height 180 --camera "0 0 0 7 0 45"
	--time 0.95 --screenshot "${WORK_DIR}/combinations_alone.png")
run("${IMAGE_DIFF}" "${last}" "${WORK_DIR}/combinations_alone.png")
if(out GREATER 40)
	message(FATAL_ERROR "decals are gone after many combinations of maps: ${out} pixels differ")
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

# Dynamic and fluid particles, solved by the GPU and by fxcore. The two agree
# particle for particle at first; rounding then sends single particles their own
# way, so later only the room they take on screen is compared.
foreach(kind dynamic fluid)
	foreach(on true false)
		file(WRITE "${WORK_DIR}/${kind}_${on}.fxeffect" "{\"format\": \"fxforge.effect\", \"version\": 1, \"duration\": 3, \"nextId\": 4, \"tracks\": [
			{\"id\": 1, \"name\": \"drops\", \"type\": \"particles\", \"enabled\": ${on}, \"start\": 0, \"end\": 3, \"blend\": \"cutout\",
			 \"transform\": {\"position\": [0, 1, 0], \"rotation\": [0, 0, 0], \"scale\": [1, 1, 1]},
			 \"data\": {\"emitter\": {\"simulation\": \"${kind}\", \"physics\": {\"radius\": 0.05}, \"rate\": 250, \"maxParticles\": 600,
				\"radius\": 0.2, \"speedMin\": 1, \"speedMax\": 1, \"lifeMin\": 9, \"lifeMax\": 9, \"gravity\": [0, -9.8, 0], \"drag\": 0,
				\"sizeOverLife\": 0.12, \"colorOverLife\": [1, 0.5, 0.1, 1]}}},
			{\"id\": 2, \"name\": \"tank\", \"type\": \"collider\", \"start\": 0, \"end\": 3,
			 \"transform\": {\"position\": [0, 1.5, 0], \"rotation\": [0, 0, 0], \"scale\": [1, 1, 1]},
			 \"data\": {\"shape\": \"box\", \"size\": [1, 3, 1], \"inside\": true}}]}")
	endforeach()
	set(view --headless --width 320 --height 180 --camera "0 0.8 0 4 30 20")
	foreach(time 0.25 2.75)
		run("${FXPLAY}" "${WORK_DIR}/${kind}_false.fxeffect" ${view} --time ${time} --screenshot "${WORK_DIR}/none.png")
		foreach(where cpu gpu)
			run("${FXPLAY}" "${WORK_DIR}/${kind}_true.fxeffect" ${view} --physics ${where} --time ${time}
				--screenshot "${WORK_DIR}/${kind}_${where}_${time}.png")
			if(where STREQUAL "gpu" AND err MATCHES "solved on the CPU")
				message(FATAL_ERROR "the GPU did not solve the ${kind} particles: ${err}")
			endif()
			run("${IMAGE_DIFF}" "${WORK_DIR}/${kind}_${where}_${time}.png" "${WORK_DIR}/none.png")
			string(STRIP "${out}" ${where})
		endforeach()
		run("${IMAGE_DIFF}" "${WORK_DIR}/${kind}_cpu_${time}.png" "${WORK_DIR}/${kind}_gpu_${time}.png")
		string(STRIP "${out}" apart)
		message(STATUS "${kind} at ${time} s: ${cpu} pixels by the CPU, ${gpu} by the GPU, ${apart} differ")
		if(cpu LESS 150)
			message(FATAL_ERROR "the ${kind} particles are not drawn")
		endif()
		math(EXPR low "${cpu} * 8 / 10")
		math(EXPR high "${cpu} * 12 / 10")
		if(gpu LESS low OR gpu GREATER high)
			message(FATAL_ERROR "${kind} particles at ${time} s cover ${gpu} pixels on the GPU, ${cpu} on the CPU")
		endif()
		math(EXPR few "${cpu} / 5")
		if(time EQUAL 0.25 AND apart GREATER few)
			message(FATAL_ERROR "the GPU's ${kind} particles are elsewhere at ${time} s: ${apart} pixels differ")
		endif()
	endforeach()
endforeach()

# The same drops as one body of liquid, in both renderers. It closes the gaps
# between the sprites, and stays where they are.
file(READ "${WORK_DIR}/fluid_true.fxeffect" drops)
string(REPLACE "\"radius\": 0.05}" "\"radius\": 0.05, \"surface\": true, \"smoothing\": 0.6}" drops "${drops}")
file(WRITE "${WORK_DIR}/liquid.fxeffect" "${drops}")
foreach(renderer vsd classic)
	set(shot ${view} --time 2.75 --renderer ${renderer} --screenshot)
	run("${FXPLAY}" "${WORK_DIR}/fluid_false.fxeffect" ${shot} "${WORK_DIR}/none.png")
	run("${FXPLAY}" "${WORK_DIR}/fluid_true.fxeffect" ${shot} "${WORK_DIR}/sprites.png")
	run("${FXPLAY}" "${WORK_DIR}/liquid.fxeffect" ${shot} "${WORK_DIR}/liquid.png")
	run("${IMAGE_DIFF}" "${WORK_DIR}/sprites.png" "${WORK_DIR}/none.png")
	string(STRIP "${out}" sprites)
	run("${IMAGE_DIFF}" "${WORK_DIR}/liquid.png" "${WORK_DIR}/none.png")
	string(STRIP "${out}" liquid)
	run("${IMAGE_DIFF}" "${WORK_DIR}/liquid.png" "${WORK_DIR}/none.png" 0.35 0.35 0.65 0.85)
	string(STRIP "${out}" inside)
	message(STATUS "liquid by ${renderer}: ${liquid} pixels, ${sprites} as sprites, ${inside} at the tank")
	math(EXPR low "${sprites} * 13 / 10")
	math(EXPR high "${sprites} * 25 / 10")
	if(liquid LESS low OR liquid GREATER high)
		message(FATAL_ERROR "the liquid covers ${liquid} pixels in ${renderer}, its sprites ${sprites}")
	endif()
	if(NOT inside EQUAL liquid)
		message(FATAL_ERROR "${renderer} draws liquid away from the tank: ${liquid} pixels, ${inside} at it")
	endif()
endforeach()

# The study tools. An effect against itself differs nowhere, against a copy
# with one property changed it does; a cost over its limit fails the command.
run("${FXTOOL}" compare "${effect}" "${effect}" "${WORK_DIR}/same.png" 0.7)
need_file("${WORK_DIR}/same.png" 1000)
if(NOT out MATCHES "\"identical\": true")
	message(FATAL_ERROR "an effect differs from itself:\n${out}")
endif()
run("${FXTOOL}" set "${effect}" sparks emitter.rate 0 -o "${WORK_DIR}/fewer.fxeffect")
run("${FXTOOL}" compare "${effect}" "${WORK_DIR}/fewer.fxeffect" "${WORK_DIR}/apart.png" 0.7)
if(NOT out MATCHES "\"identical\": false" OR NOT out MATCHES "emitter.rate")
	message(FATAL_ERROR "a changed copy compares as the same:\n${out}")
endif()
run("${FXTOOL}" compare "${effect}" "${WORK_DIR}/still.png" "${WORK_DIR}/reference.png" 0.7)
need_file("${WORK_DIR}/reference.png" 1000)
run("${FXTOOL}" variants "${effect}" "${WORK_DIR}/variants.png" sparks emitter.rate 5 50)
need_file("${WORK_DIR}/variants.png" 2000)
set(cost "{\"path\": \"${effect}\", \"duration\": 1, \"fps\": 10, \"width\": 320, \"height\": 180, \"budget\": {\"particles\": 100000, \"drawCalls\": 0}}")
run("${FXTOOL}" call effect_cost "${cost}")
foreach(what [["frames": 10]] [["withinBudget": false]] [["gpuRelative"]] [["track": "sparks"]])
	string(FIND "${out}" "${what}" at)
	if(at EQUAL -1)
		message(FATAL_ERROR "the cost lacks ${what}:\n${out}")
	endif()
endforeach()
execute_process(COMMAND "${FXTOOL}" cost "${effect}" drawCalls 0 RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT code EQUAL 1 OR NOT out MATCHES "OVER")
	message(FATAL_ERROR "a cost over its limit exits with ${code}:\n${out}\n${err}")
endif()

# With a glow the picture is one of floats, which a subtract track could take
# below black: the light drawn over it would then be missing. A glow too weak
# to see changes nothing. The marks are a decal pair and a mesh pair.
foreach(renderer vsd classic)
	foreach(strength 0 0.001)
		set(marks "")
		set(id 1)
		foreach(blend subtract additive)
			string(APPEND marks ",{\"id\": ${id}, \"name\": \"${blend} mark\", \"type\": \"decal\", \"start\": 0, \"end\": 1, \"blend\": \"${blend}\",
				\"transform\": {\"position\": [-1.2, 0, 0], \"rotation\": [0, 0, 0], \"scale\": [1, 1, 1]},
				\"tint\": [0.6, 0.5, 0.4, 1], \"data\": {\"texture\": \"dot\", \"size\": [2, 1, 2]}}")
			math(EXPR id "${id} + 1")
			string(APPEND marks ",{\"id\": ${id}, \"name\": \"${blend} orb\", \"type\": \"mesh\", \"start\": 0, \"end\": 1, \"blend\": \"${blend}\",
				\"transform\": {\"position\": [1.2, 0.6, 0], \"rotation\": [0, 0, 0], \"scale\": [1, 1, 1]},
				\"tint\": [0.6, 0.5, 0.4, 1], \"data\": {\"model\": \"${SOURCE_DIR}/samples/models/orb.glb\"}}")
			math(EXPR id "${id} + 1")
		endforeach()
		string(SUBSTRING "${marks}" 1 -1 marks)
		file(WRITE "${WORK_DIR}/dark_${strength}.fxeffect" "{\"format\": \"fxforge.effect\", \"version\": 1, \"duration\": 1, \"nextId\": 5,
			\"glow\": {\"strength\": ${strength}, \"threshold\": 0.9, \"radius\": 0.3}, \"tracks\": [${marks}]}")
		run("${FXPLAY}" "${WORK_DIR}/dark_${strength}.fxeffect" --headless --renderer ${renderer} --width 320 --height 180
			--camera "0 0.3 0 5 20 35" --time 0.5 --screenshot "${WORK_DIR}/dark_${strength}.png")
	endforeach()
	run("${IMAGE_DIFF}" "${WORK_DIR}/dark_0.png" "${WORK_DIR}/dark_0.001.png")
	if(out GREATER 40)
		message(FATAL_ERROR "${renderer}: a glow makes what follows a subtract track darker: ${out} pixels differ")
	endif()
endforeach()
