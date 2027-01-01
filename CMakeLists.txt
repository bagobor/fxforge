# FX Forge - game effects editor.
#
# Dependencies are fetched at configure time at pinned versions. gamegui
# (bagobor/gamegui) brings its own dependencies (FreeType, libpng, Luau,
# LuaBridge3, glm); this file adds GLFW, nlohmann/json, cgltf, stb, miniaudio
# and doctest.
cmake_minimum_required(VERSION 3.24)
project(fxforge LANGUAGES C CXX)

option(FXFORGE_BUILD_EDITOR "Build the editor (needs Vulkan)" ON)
option(FXFORGE_BUILD_TESTS "Build the unit tests" ON)
option(FXFORGE_VSD "Build the vsd-render viewport backend (the default renderer)" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Under Emscripten (web/build.sh) only fxcore and the browser player build:
# no Vulkan, no editor, no tools. See web/CMakeLists.txt.
if(EMSCRIPTEN)
	set(FXFORGE_BUILD_EDITOR OFF CACHE BOOL "" FORCE)
	set(FXFORGE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
	# nlohmann/json reports bad files with C++ exceptions, which the loaders
	# catch: WebAssembly's exception handling in every object file.
	add_compile_options(-fwasm-exceptions)
	add_link_options(-fwasm-exceptions)
	# Four lanes for the particle solver. Safari has them since 16.4, the
	# other browsers since 2021.
	add_compile_options(-msimd128)
	# No C++ modules here; the scanner would run without the --use-port
	# flags and miss the ports' headers.
	set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
endif()

include(FetchContent)

# gamegui (bagobor/gamegui), for the editor and its browser build
set(FXFORGE_GAMEGUI_TAG abacaf4ba2c0c31e0cebbf2a7b3dad70e35ec37e)
set(FXFORGE_SLANG_EFFECTS_TAG 7824fc299b58b6d1a08aa4d4ea4e0f75be7c46a9)  # main: Windows Slang runtime (PR 1)

# Windows: every program here takes and gives paths in UTF-8, as GLFW, gamegui
# and the file dialogs do. The manifest makes UTF-8 the process's code page;
# see cmake/utf8.manifest.
function(fx_utf8_paths target)
	if(MSVC)
		target_sources(${target} PRIVATE ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/cmake/utf8.manifest)
	endif()
endfunction()

# glm is declared here first; gamegui declares the same tag and reuses it.
FetchContent_Declare(glm
	GIT_REPOSITORY https://github.com/g-truc/glm.git
	GIT_TAG        1.0.3
	GIT_SHALLOW    TRUE)

FetchContent_Declare(nlohmann_json
	GIT_REPOSITORY https://github.com/nlohmann/json.git
	GIT_TAG        v3.12.0
	GIT_SHALLOW    TRUE)

FetchContent_Declare(cgltf
	GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
	GIT_TAG        v1.15
	GIT_SHALLOW    TRUE
	SOURCE_SUBDIR  none)

FetchContent_Declare(stb
	GIT_REPOSITORY https://github.com/nothings/stb.git
	GIT_TAG        6b5799bae8a1fe3792691ef4b72ae26434c3e799
	SOURCE_SUBDIR  none)

FetchContent_Declare(miniaudio
	GIT_REPOSITORY https://github.com/mackron/miniaudio.git
	GIT_TAG        0.11.26
	GIT_SHALLOW    TRUE
	SOURCE_SUBDIR  none)

set(JSON_BuildTests OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(glm nlohmann_json cgltf stb miniaudio)

# ---------------------------------------------------------------------------
# fxcore: effect model, runtime, assets. No GPU or UI.
# ---------------------------------------------------------------------------
add_library(fxcore STATIC
	src/core/curve.h
	src/core/effect.h src/core/effect.cpp
	src/core/serialize.h src/core/serialize.cpp
	src/core/random.h
	src/core/particles.h src/core/particles.cpp
	src/core/particle_solver.h src/core/particle_solver.cpp
	src/core/bake.h src/core/bake.cpp
	src/core/model.h src/core/model.cpp
	src/core/assets.h src/core/assets.cpp
	src/core/audio.h src/core/audio.cpp
	src/core/player.h src/core/player.cpp
	src/core/properties.h src/core/properties.cpp
	src/core/parameters.h src/core/parameters.cpp
	src/core/gizmo.h src/core/gizmo.cpp
	src/core/view_gizmo.h src/core/view_gizmo.cpp
	src/core/edits.h src/core/edits.cpp
	src/core/inspect.h src/core/inspect.cpp
	src/core/process.h src/core/process.cpp
	src/core/live_ipc.h src/core/live_ipc.cpp
	src/core/version.h
	src/core/cost.h src/core/cost.cpp
	src/core/picture.h src/core/picture.cpp
	src/core/video.h src/core/video.cpp
	src/core/godot_export.h src/core/godot_export.cpp
	src/core/third_party.cpp)
target_include_directories(fxcore PUBLIC src)
target_include_directories(fxcore SYSTEM PRIVATE
	${cgltf_SOURCE_DIR} ${stb_SOURCE_DIR} ${miniaudio_SOURCE_DIR})
target_link_libraries(fxcore PUBLIC glm::glm nlohmann_json::nlohmann_json)
if(WIN32)
	target_link_libraries(fxcore PUBLIC ws2_32 advapi32)	# live_ipc's sockets and their folder's access list
endif()
target_compile_definitions(fxcore PUBLIC GLM_ENABLE_EXPERIMENTAL GLM_FORCE_DEPTH_ZERO_TO_ONE)
if(APPLE)
	target_link_libraries(fxcore PRIVATE "-framework CoreAudio" "-framework AudioToolbox" "-framework CoreFoundation")
elseif(UNIX)
	find_package(Threads REQUIRED)
	target_link_libraries(fxcore PRIVATE Threads::Threads ${CMAKE_DL_LIBS} m)
endif()
if(MSVC)
	target_compile_options(fxcore PRIVATE /W4)
else()
	target_compile_options(fxcore PRIVATE -Wall -Wextra)
endif()

if(EMSCRIPTEN)
	add_subdirectory(web)
	return()
endif()

# ---------------------------------------------------------------------------
# fxtool: effect files from the command line and over MCP. No GPU or UI.
# ---------------------------------------------------------------------------
add_executable(fxtool
	src/tool/main.cpp
	src/tool/tools.h src/tool/tools.cpp src/tool/support.cpp src/tool/study_tools.cpp
	src/tool/live_tools.h src/tool/live_tools.cpp
	src/tool/mcp.cpp)
target_link_libraries(fxtool PRIVATE fxcore)
fx_utf8_paths(fxtool)
if(MSVC)
	target_compile_options(fxtool PRIVATE /W4)
else()
	target_compile_options(fxtool PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(FXFORGE_BUILD_TESTS)
	FetchContent_Declare(doctest
		GIT_REPOSITORY https://github.com/doctest/doctest.git
		GIT_TAG        v2.5.3
		GIT_SHALLOW    TRUE
		SOURCE_SUBDIR  none)
	FetchContent_MakeAvailable(doctest)
	enable_testing()
	add_executable(fxcore_tests
		tests/main.cpp
		tests/curve_test.cpp
		tests/effect_test.cpp
		tests/particles_test.cpp
		tests/particle_solver_test.cpp
		tests/model_test.cpp
		tests/player_test.cpp
		tests/decal_test.cpp
		tests/parameter_test.cpp
		tests/ribbon_light_test.cpp
		tests/gizmo_test.cpp
		tests/view_gizmo_test.cpp
		tests/tools_test.cpp
		tests/godot_export_test.cpp
		tests/text_edit_test.cpp
		tests/utf8_path_test.cpp
		tests/live_commands_test.cpp
		tests/live_ipc_test.cpp
		tests/live_tools_test.cpp
		tests/study_test.cpp
		src/tool/tools.h src/tool/tools.cpp src/tool/support.cpp src/tool/study_tools.cpp
		src/tool/live_tools.h src/tool/live_tools.cpp
		src/editor/editor_state.h src/editor/editor_state.cpp
		src/editor/live_commands.h src/editor/live_commands.cpp
		src/editor/text_edit.h src/editor/text_edit.cpp)
	target_include_directories(fxcore_tests SYSTEM PRIVATE ${doctest_SOURCE_DIR})
	target_link_libraries(fxcore_tests PRIVATE fxcore)
	fx_utf8_paths(fxcore_tests)
	target_compile_definitions(fxcore_tests PRIVATE FXFORGE_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/samples")
	add_test(NAME fxcore_tests COMMAND fxcore_tests)

	# fxtool, as a command and as an MCP server, on the samples.
	add_test(NAME fxtool_validate
		COMMAND fxtool validate
			samples/effects/arcane_burst.fxeffect samples/effects/fire_fountain.fxeffect
			samples/effects/fireball.fxeffect samples/effects/gravity_well.fxeffect
			samples/effects/tentacle_summon.fxeffect samples/effects/rockfall.fxeffect
			samples/effects/water_pour.fxeffect samples/effects/flame.fxeffect
			samples/effects/smoke.fxeffect samples/effects/surface_decals.fxeffect
			samples/effects/charged_strike.fxeffect samples/effects/sword_dance.fxeffect
		WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
	add_test(NAME fxtool_mcp
		COMMAND ${CMAKE_COMMAND} -DFXTOOL=$<TARGET_FILE:fxtool> -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
			-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/mcp_test -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_test.cmake)
endif()

option(FXFORGE_HOT_RELOAD "The editor recooks fx.slang when it changes (links Slang; turn off for a release build)" ON)
option(FXFORGE_RENDER_TESTS "Also test drawing: needs a Vulkan device (a software one will do)" OFF)

# ---------------------------------------------------------------------------
# Renderer and editor
# ---------------------------------------------------------------------------
if(FXFORGE_BUILD_EDITOR)
	find_package(Vulkan REQUIRED)

	# gamegui: the library and its Vulkan render device only.
	set(GAMEGUI_BUILD_SAMPLE OFF CACHE BOOL "" FORCE)
	set(GAMEGUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
	set(GAMEGUI_DEVTOOLS OFF CACHE BOOL "" FORCE)	# the editor has no DevTools server
	set(GAMEGUI_RENDERER_OPENGL OFF CACHE BOOL "" FORCE)
	set(GAMEGUI_RENDERER_METAL OFF CACHE BOOL "" FORCE)
	set(GAMEGUI_RENDERER_SOFTWARE OFF CACHE BOOL "" FORCE)
	set(GAMEGUI_RENDERER_VULKAN ON CACHE STRING "" FORCE)
	FetchContent_Declare(gamegui
		GIT_REPOSITORY https://github.com/bagobor/gamegui.git
		GIT_TAG        ${FXFORGE_GAMEGUI_TAG})

	set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
	set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
	set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
	set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
	FetchContent_Declare(glfw
		GIT_REPOSITORY https://github.com/glfw/glfw.git
		GIT_TAG        3.4
		GIT_SHALLOW    TRUE)

	# nativefiledialog-extended: the system's own file dialogs, for Open,
	# Save as, the Godot export and the inspector's file fields. On Linux it
	# asks the desktop's portal over D-Bus (it needs the dbus-1 headers), so
	# GNOME and KDE each show their own dialog and GTK is not linked in.
	set(NFD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
	set(NFD_INSTALL OFF CACHE BOOL "" FORCE)
	if(UNIX AND NOT APPLE)
		set(NFD_PORTAL ON CACHE BOOL "" FORCE)
	endif()
	FetchContent_Declare(nfd
		GIT_REPOSITORY https://github.com/btzy/nativefiledialog-extended.git
		GIT_TAG        v1.4.1
		GIT_SHALLOW    TRUE)
	FetchContent_MakeAvailable(gamegui glfw nfd)

	# slang-effects (bagobor/slang-effects): sfxc cooks src/render/shaders/*.slang
	# into packages of SPIR-V, bindings, vertex inputs and render state, and
	# sfx::vk makes the pipelines from them. Declared before vsd-render, which
	# fetches it too, so both use this pin. It fetches the Slang SDK for the
	# cooker, or uses -DSLANG_ROOT=<sdk>. For a local checkout:
	# -DFETCHCONTENT_SOURCE_DIR_SLANG_EFFECTS=<path>.
	set(SFX_BUILD_TESTS OFF)
	set(SFX_BUILD_MTL OFF)
	set(SFX_BUILD_VK ON)
	set(SFX_BUILD_COOKER ON)
	set(SFX_BUILD_RELOAD ${FXFORGE_HOT_RELOAD})
	FetchContent_Declare(slang_effects
		GIT_REPOSITORY https://github.com/bagobor/slang-effects.git
		GIT_TAG        ${FXFORGE_SLANG_EFFECTS_TAG})
	FetchContent_MakeAvailable(slang_effects)

	# Shaders: Slang -> packages -> C headers in the build tree. fx_single is
	# fx without the multiview shadow casters, for devices without multiview.
	set(FX_SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/render/shaders)
	set(FX_SHADER_OUT ${CMAKE_CURRENT_BINARY_DIR}/shaders)
	file(MAKE_DIRECTORY ${FX_SHADER_OUT})
	set(FX_SHADER_HEADERS)
	function(fx_cook name source)
		set(pkg ${FX_SHADER_OUT}/${name}.sfxpkg)
		set(header ${FX_SHADER_OUT}/${name}_sfxpkg.h)
		add_custom_command(OUTPUT ${pkg}
			COMMAND sfxc -O2 -matrix-layout-column-major --target spirv ${ARGN}
				${FX_SHADER_DIR}/${source} -o ${pkg} --depfile ${pkg}.d
			DEPENDS sfxc $<TARGET_FILE:sfxc> ${FX_SHADER_DIR}/${source}
			DEPFILE ${pkg}.d
			COMMENT "sfxc ${source} -> ${name}.sfxpkg"
			VERBATIM)
		add_custom_command(OUTPUT ${header}
			COMMAND ${CMAKE_COMMAND} -DIN=${pkg} -DOUT=${header} -DNAME=${name}_sfxpkg
				-P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFile.cmake
			DEPENDS ${pkg} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFile.cmake
			VERBATIM)
		set(FX_SHADER_HEADERS ${FX_SHADER_HEADERS} ${header} PARENT_SCOPE)
	endfunction()
	fx_cook(fx fx.slang)
	fx_cook(fx_single fx.slang -DFX_NO_MULTIVIEW)
	fx_cook(blit blit.slang)
	fx_cook(sim sim.slang)
	fx_cook(fluid fluid.slang)
	fx_cook(glow glow.slang)

	add_library(fxrender STATIC
		src/render/vk_context.h src/render/vk_context.cpp
		src/render/vk_utils.h src/render/vk_utils.cpp
		src/render/gpu_particles.h src/render/gpu_particles.cpp
		src/render/fluid_screen.h src/render/fluid_surface.h src/render/fluid_surface.cpp
		src/render/renderer3d.h src/render/renderer3d.cpp
		src/render/glow_levels.h src/render/glow_view.h src/render/glow_view.cpp
		src/render/viewport_renderer.h src/render/viewport_renderer.cpp
		src/render/camera.h
		${FX_SHADER_HEADERS})
	target_include_directories(fxrender PUBLIC src PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/shaders)
	target_link_libraries(fxrender PUBLIC fxcore Vulkan::Vulkan glfw PRIVATE sfx::vk)

	# The embedded packages hold the techniques the renderers ask for. No GPU.
	if(FXFORGE_BUILD_TESTS)
		add_executable(fxrender_package_tests tests/main.cpp tests/shader_package_test.cpp ${FX_SHADER_HEADERS})
		target_include_directories(fxrender_package_tests SYSTEM PRIVATE ${doctest_SOURCE_DIR})
		target_include_directories(fxrender_package_tests PRIVATE ${FX_SHADER_OUT})
		target_link_libraries(fxrender_package_tests PRIVATE sfx::sfx)
		add_test(NAME fxrender_package_tests COMMAND fxrender_package_tests)
	endif()

	# vsd-render (bagobor/vsd-render): the default viewport backend. It draws
	# the lit, shadowed scene; Renderer3D draws the rest over it.
	# For a local checkout: -DFETCHCONTENT_SOURCE_DIR_VSD_RENDER=<path>.
	if(FXFORGE_VSD)
		# One copy of cgltf and stb_image: fxcore compiles their
		# implementations, vsd-render uses the same headers.
		add_library(cgltf INTERFACE)
		target_include_directories(cgltf SYSTEM INTERFACE ${cgltf_SOURCE_DIR})
		add_library(stb_image INTERFACE)
		target_include_directories(stb_image SYSTEM INTERFACE ${stb_SOURCE_DIR})
		# vsd-render downloads both headers even when these targets exist.
		# The first declaration wins, so these point it at the copies above.
		FetchContent_Declare(cgltf_header SOURCE_DIR ${cgltf_SOURCE_DIR} SOURCE_SUBDIR none)
		FetchContent_Declare(stb_image_header SOURCE_DIR ${stb_SOURCE_DIR} SOURCE_SUBDIR none)
		set(VSD_THIRD_PARTY_IMPLEMENTATIONS OFF CACHE BOOL "" FORCE)
		set(VSD_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
		set(VSD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
		FetchContent_Declare(vsd_render
			GIT_REPOSITORY https://github.com/bagobor/vsd-render.git
			GIT_TAG        db342c46e3cfd3d3c4135410bccbe424b7f324ca)  # bagobor/vsd-render main (PR 3 merged)
		FetchContent_MakeAvailable(vsd_render)
		target_sources(fxrender PRIVATE
			src/render/vsd_viewport_renderer.h src/render/vsd_viewport_renderer.cpp)
		target_link_libraries(fxrender PRIVATE vsd::render)
		target_compile_definitions(fxrender PRIVATE FXFORGE_WITH_VSD=1)
	endif()

	add_executable(fxforge
		src/editor/main.cpp
		src/editor/editor_app.h src/editor/editor_app.cpp
		src/editor/editor_state.h src/editor/editor_state.cpp
		src/editor/live_commands.h src/editor/live_commands.cpp
		src/editor/view.h
		src/editor/gui_host.h src/editor/gui_host.cpp
		src/editor/draw2d.h src/editor/draw2d.cpp
		src/editor/file_dialog.h src/editor/file_dialog.cpp
		src/editor/text_edit.h src/editor/text_edit.cpp
		src/editor/timeline_view.h src/editor/timeline_view.cpp
		src/editor/toolbar_view.h src/editor/toolbar_view.cpp
		src/editor/curve_view.h src/editor/curve_view.cpp
		src/editor/inspector.h src/editor/inspector.cpp
		src/editor/viewport_view.h src/editor/viewport_view.cpp)
	if(APPLE)
		# the Save panel of macOS, see the file's head
		target_sources(fxforge PRIVATE src/editor/file_dialog_mac.mm)
		# Compiled by the C++ compiler as Objective-C++. Enabling the OBJCXX
		# language instead would also change how the dependencies' .m files
		# are built.
		set_source_files_properties(src/editor/file_dialog_mac.mm PROPERTIES
			LANGUAGE CXX COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc")
		target_link_libraries(fxforge PRIVATE "-framework Cocoa" "-framework UniformTypeIdentifiers")
	endif()
	target_include_directories(fxforge PRIVATE src)
	target_link_libraries(fxforge PRIVATE fxrender guilib guiplatform_vulkan glfw nfd)
	fx_utf8_paths(fxforge)
	target_compile_definitions(fxforge PRIVATE
		FXFORGE_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
		FXFORGE_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/samples"
		GAMEGUI_DATA_DIR="${gamegui_SOURCE_DIR}/bin/data")
	if(FXFORGE_VSD)
		vsd_copy_shaders(fxforge)
	endif()
	# Shader hot reload: the editor cooks src/render/shaders/fx.slang itself
	# (or a copy, --shader-dir) and swaps the pipelines when it changes.
	if(FXFORGE_HOT_RELOAD)
		target_link_libraries(fxforge PRIVATE sfx::reload)
		target_compile_definitions(fxforge PRIVATE
			FXFORGE_HOT_RELOAD=1
			FXFORGE_SHADER_DIR="${FX_SHADER_DIR}")
		set_target_properties(fxforge PROPERTIES BUILD_RPATH "${SLANG_ROOT}/lib")
		# On Windows, slang-compiler.dll and its modules go next to fxforge.exe,
		# which Windows searches before PATH (a Vulkan SDK there has a Slang of
		# its own).
		sfx_copy_slang_runtime(fxforge)
	endif()

	# fxplay: the effect alone, in a window or offscreen, with stills, contact
	# sheets and video. No GUI library.
	add_executable(fxplay src/player/main.cpp)
	target_link_libraries(fxplay PRIVATE fxrender glfw)
	fx_utf8_paths(fxplay)
	target_compile_definitions(fxplay PRIVATE
		FXFORGE_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/samples")

	# Headless drawing, end to end: a still and a contact sheet from the
	# player, a short video with sound, the editor offscreen, and a picture
	# through fxtool.
	if(FXFORGE_BUILD_TESTS AND FXFORGE_RENDER_TESTS)
		add_executable(image_diff tests/image_diff.cpp)
		target_include_directories(image_diff SYSTEM PRIVATE ${stb_SOURCE_DIR})
		target_link_libraries(image_diff PRIVATE fxcore)	# stb_image's implementation
		fx_utf8_paths(image_diff)
		add_test(NAME render_headless
			COMMAND ${CMAKE_COMMAND} -DFXPLAY=$<TARGET_FILE:fxplay> -DFXFORGE=$<TARGET_FILE:fxforge>
				-DFXTOOL=$<TARGET_FILE:fxtool> -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
				-DIMAGE_DIFF=$<TARGET_FILE:image_diff>
				-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/render_test -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/render_test.cmake)
		add_test(NAME editor_dropdown
			COMMAND ${CMAKE_COMMAND} -DFXFORGE=$<TARGET_FILE:fxforge> -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
				-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/dropdown_test -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/dropdown_test.cmake)
		add_test(NAME editor_undo
			COMMAND ${CMAKE_COMMAND} -DFXFORGE=$<TARGET_FILE:fxforge> -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
				-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/undo_test -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/undo_test.cmake)
		# two headless editors driven through fxtool
		find_package(Python3 COMPONENTS Interpreter)
		if(Python3_FOUND)
			add_test(NAME editor_live
				COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/live_test.py $<TARGET_FILE:fxforge>
					$<TARGET_FILE:fxtool> ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/live_test)
		endif()
		if(FXFORGE_HOT_RELOAD)
			add_test(NAME shader_reload
				COMMAND ${CMAKE_COMMAND} -DFXFORGE=$<TARGET_FILE:fxforge> -DIMAGE_DIFF=$<TARGET_FILE:image_diff>
					-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR} -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/shader_reload_test
					-P ${CMAKE_CURRENT_SOURCE_DIR}/tests/shader_reload_test.cmake)
		endif()
	endif()
endif()
