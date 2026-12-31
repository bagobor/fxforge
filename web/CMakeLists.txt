# The browser builds, made by web/build.sh with Emscripten; the root
# CMakeLists.txt comes here instead of building the editor and tools.
#   fxweb   the player (index.html): WebGPU, or WebGL 2 where the browser
#           has no WebGPU
#   fxedit  the editor (editor.html): the native editor's sources with
#           FXFORGE_NO_VULKAN, drawing through the same backends, with
#           gamegui over them

# ---------------------------------------------------------------------------
# Shaders: the desktop's Slang sources, cooked to WGSL, and that to GLSL
# ---------------------------------------------------------------------------
# slang-effects' package reader and sfx_wgpu are compiled to wasm here; sfxc,
# the cooker, runs at build time, so it is compiled for the build machine in a
# CMake build of its own. The first configure of that one downloads the Slang
# SDK, unless SLANG_ROOT names one. SFXC_EXE names a cooker that is there
# already: the native build's is build/_deps/slang_effects-build/sfxc.
set(SFX_BUILD_TESTS OFF)
set(SFX_BUILD_VK OFF)
set(SFX_BUILD_MTL OFF)
set(SFX_BUILD_COOKER OFF)
set(SFX_BUILD_WGPU ON)
FetchContent_Declare(slang_effects
	GIT_REPOSITORY https://github.com/bagobor/slang-effects.git
	GIT_TAG        ${FXFORGE_SLANG_EFFECTS_TAG}
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(slang_effects)

set(SFXC_EXE "" CACHE FILEPATH "An sfxc of the build machine to cook the shaders with; empty builds one")
if(SFXC_EXE)
	set(FXWEB_SFXC "${SFXC_EXE}")
	set(FXWEB_SFXC_DEPENDS "${SFXC_EXE}")
else()
	include(ExternalProject)
	set(FXWEB_SFXC_DIR "${CMAKE_CURRENT_BINARY_DIR}/sfxc-host")
	set(FXWEB_SFXC "${FXWEB_SFXC_DIR}/sfxc${CMAKE_HOST_EXECUTABLE_SUFFIX}")
	set(FXWEB_SFXC_ARGS -DCMAKE_BUILD_TYPE=Release -DSFX_BUILD_TESTS=OFF -DSFX_BUILD_VK=OFF -DSFX_BUILD_MTL=OFF
		-DSFX_BUILD_WGPU=OFF)
	if(SLANG_ROOT)
		list(APPEND FXWEB_SFXC_ARGS "-DSLANG_ROOT=${SLANG_ROOT}")
	endif()
	# without Emscripten's toolchain file: this one is not cross-compiled
	ExternalProject_Add(sfxc_host
		SOURCE_DIR "${slang_effects_SOURCE_DIR}"
		BINARY_DIR "${FXWEB_SFXC_DIR}"
		CMAKE_ARGS ${FXWEB_SFXC_ARGS}
		BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target sfxc
		INSTALL_COMMAND ""
		BUILD_BYPRODUCTS "${FXWEB_SFXC}"
		BUILD_ALWAYS TRUE)
	# the target orders the builds, the file cooks again when sfxc changes
	set(FXWEB_SFXC_DEPENDS sfxc_host "${FXWEB_SFXC}")
endif()

set(FXWEB_SHADER_DIR ${PROJECT_SOURCE_DIR}/src/render/shaders)
set(FXWEB_SHADER_OUT ${CMAKE_CURRENT_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${FXWEB_SHADER_OUT})
set(FXWEB_SHADER_HEADERS)
function(fxweb_cook name source)
	set(pkg ${FXWEB_SHADER_OUT}/${name}.sfxpkg)
	set(header ${FXWEB_SHADER_OUT}/${name}_sfxpkg.h)
	add_custom_command(OUTPUT ${pkg}
		COMMAND ${FXWEB_SFXC} -O2 -matrix-layout-column-major --target wgsl -DFX_WEB
			${FXWEB_SHADER_DIR}/${source} -o ${pkg} --depfile ${pkg}.d
		DEPENDS ${FXWEB_SFXC_DEPENDS} ${FXWEB_SHADER_DIR}/${source}
		DEPFILE ${pkg}.d
		COMMENT "sfxc ${source} -> ${name}.sfxpkg (WGSL)"
		VERBATIM)
	add_custom_command(OUTPUT ${header}
		COMMAND ${CMAKE_COMMAND} -DIN=${pkg} -DOUT=${header} -DNAME=${name}_sfxpkg
			-P ${PROJECT_SOURCE_DIR}/cmake/EmbedFile.cmake
		DEPENDS ${pkg} ${PROJECT_SOURCE_DIR}/cmake/EmbedFile.cmake
		VERBATIM)
	set(FXWEB_SHADER_HEADERS ${FXWEB_SHADER_HEADERS} ${header} PARENT_SCOPE)
endfunction()
fxweb_cook(fx_web fx_web.slang)
fxweb_cook(fluid_web fluid.slang)
fxweb_cook(glow_web glow.slang)

# WebGL 2's: sfxc cooks the same sources with FX_GL, and tools/wgsl2glsl turns
# that WGSL into the GLSL ES 3.00 of a header. It is Rust, for naga, and cargo
# builds it for the build machine. WGSL2GLSL_EXE names one that is there already.
set(WGSL2GLSL_EXE "" CACHE FILEPATH "A wgsl2glsl of the build machine; empty builds one with cargo")
if(WGSL2GLSL_EXE)
	set(FXWEB_WGSL2GLSL "${WGSL2GLSL_EXE}")
else()
	find_program(CARGO_EXE cargo HINTS "$ENV{HOME}/.cargo/bin")
	if(NOT CARGO_EXE)
		message(FATAL_ERROR "The browser build needs cargo (https://rustup.rs) for tools/wgsl2glsl, "
			"or WGSL2GLSL_EXE to name a built one")
	endif()
	set(FXWEB_WGSL2GLSL_SOURCE ${PROJECT_SOURCE_DIR}/tools/wgsl2glsl)
	set(FXWEB_WGSL2GLSL_DIR ${CMAKE_CURRENT_BINARY_DIR}/wgsl2glsl)
	# Name the build machine as the target: cargo may be set to another one
	# (CARGO_BUILD_TARGET, build.target), and that moves the program too.
	execute_process(COMMAND ${CARGO_EXE} -vV OUTPUT_VARIABLE FXWEB_CARGO_VERSION COMMAND_ERROR_IS_FATAL ANY)
	if(NOT FXWEB_CARGO_VERSION MATCHES "host: ([^\r\n]+)")
		message(FATAL_ERROR "${CARGO_EXE} -vV names no host:\n${FXWEB_CARGO_VERSION}")
	endif()
	set(FXWEB_CARGO_HOST ${CMAKE_MATCH_1})
	set(FXWEB_WGSL2GLSL
		${FXWEB_WGSL2GLSL_DIR}/${FXWEB_CARGO_HOST}/release/wgsl2glsl${CMAKE_HOST_EXECUTABLE_SUFFIX})
	add_custom_command(OUTPUT ${FXWEB_WGSL2GLSL}
		COMMAND ${CARGO_EXE} build --release --locked --manifest-path ${FXWEB_WGSL2GLSL_SOURCE}/Cargo.toml
			--target ${FXWEB_CARGO_HOST} --target-dir ${FXWEB_WGSL2GLSL_DIR}
		# cargo leaves the file alone when only its date is old
		COMMAND ${CMAKE_COMMAND} -E touch_nocreate ${FXWEB_WGSL2GLSL}
		DEPENDS ${FXWEB_WGSL2GLSL_SOURCE}/Cargo.toml ${FXWEB_WGSL2GLSL_SOURCE}/Cargo.lock
			${FXWEB_WGSL2GLSL_SOURCE}/src/main.rs
		COMMENT "cargo build wgsl2glsl"
		VERBATIM)
endif()
function(fxweb_cook_gl name source)
	set(pkg ${FXWEB_SHADER_OUT}/${name}.sfxpkg)
	set(wgsl ${FXWEB_SHADER_OUT}/${name})
	set(header ${FXWEB_SHADER_OUT}/${name}_glsl.h)
	add_custom_command(OUTPUT ${pkg}
		COMMAND ${FXWEB_SFXC} -O2 -matrix-layout-column-major --target wgsl -DFX_WEB -DFX_GL
			${FXWEB_SHADER_DIR}/${source} -o ${pkg} --depfile ${pkg}.d
		DEPENDS ${FXWEB_SFXC_DEPENDS} ${FXWEB_SHADER_DIR}/${source}
		DEPFILE ${pkg}.d
		COMMENT "sfxc ${source} -> ${name}.sfxpkg (WGSL for WebGL 2)"
		VERBATIM)
	add_custom_command(OUTPUT ${header}
		# into an empty folder: an entry point that is gone leaves no file
		COMMAND ${CMAKE_COMMAND} -E rm -rf ${wgsl}
		COMMAND ${FXWEB_SFXC} --extract ${wgsl} ${pkg}
		COMMAND ${FXWEB_WGSL2GLSL} ${wgsl} ${header}
		DEPENDS ${pkg} ${FXWEB_WGSL2GLSL}
		COMMENT "wgsl2glsl ${name}.sfxpkg -> ${name}_glsl.h"
		VERBATIM)
	set(FXWEB_SHADER_HEADERS ${FXWEB_SHADER_HEADERS} ${header} PARENT_SCOPE)
endfunction()
fxweb_cook_gl(fx_gl fx_web.slang)
fxweb_cook_gl(fluid_gl fluid.slang)
fxweb_cook_gl(glow_gl glow.slang)

# one target makes them, so that fxweb and fxedit do not both cook
add_custom_target(fxweb_shaders DEPENDS ${FXWEB_SHADER_HEADERS})

add_executable(fxweb
	src/main.cpp
	src/stage.h src/stage.cpp
	src/page.h src/page.cpp
	src/backend.h src/backend.cpp
	src/scene_plan.h src/scene_plan.cpp
	src/web_gpu.h src/web_gpu.cpp
	src/scene_renderer.h src/scene_renderer.cpp
	src/fluid_renderer.h src/fluid_renderer.cpp
	src/glow_renderer.h src/glow_renderer.cpp
	src/web_gl.h src/web_gl.cpp
	src/scene_renderer_gl.h src/scene_renderer_gl.cpp
	src/fluid_renderer_gl.h src/fluid_renderer_gl.cpp
	src/glow_renderer_gl.h src/glow_renderer_gl.cpp)
target_include_directories(fxweb PRIVATE src ${PROJECT_SOURCE_DIR}/src ${FXWEB_SHADER_OUT})
target_link_libraries(fxweb PRIVATE fxcore sfx::wgpu)
add_dependencies(fxweb fxweb_shaders)
set(FXWEB_PORTS --use-port=emdawnwebgpu --use-port=contrib.glfw3)
target_compile_options(fxweb PRIVATE ${FXWEB_PORTS} -Wall -Wextra)
target_link_options(fxweb PRIVATE ${FXWEB_PORTS}
	-sALLOW_MEMORY_GROWTH=1
	-sINITIAL_MEMORY=64MB
	-sSTACK_SIZE=1MB
	-sENVIRONMENT=web
	-sMIN_WEBGL_VERSION=2
	-sMAX_WEBGL_VERSION=2
	-sEXPORTED_RUNTIME_METHODS=ccall,UTF8ToString,stringToNewUTF8
	# the sample effects, models, sounds and textures, at /samples
	"SHELL:--preload-file ${PROJECT_SOURCE_DIR}/samples@/samples")
# The packager reads the samples at link time: relink when any of them changes.
file(GLOB_RECURSE FXWEB_DATA CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/samples/*)
list(JOIN FXWEB_DATA ";" FXWEB_DATA)
set_target_properties(fxweb PROPERTIES SUFFIX ".js" LINK_DEPENDS "${FXWEB_DATA}")

# ---------------------------------------------------------------------------
# fxedit
# ---------------------------------------------------------------------------
set(GAMEGUI_BUILD_SAMPLE OFF CACHE BOOL "" FORCE)
set(GAMEGUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GAMEGUI_DEVTOOLS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(gamegui
	GIT_REPOSITORY https://github.com/bagobor/gamegui.git
	GIT_TAG        ${FXFORGE_GAMEGUI_TAG}
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(gamegui)

set(FX_EDITOR_DIR ${PROJECT_SOURCE_DIR}/src/editor)
add_executable(fxedit
	src/editor_main.cpp
	src/file_dialog_web.cpp
	src/stage.h src/stage.cpp
	src/page.h src/page.cpp
	src/backend.h src/backend.cpp
	src/scene_plan.h src/scene_plan.cpp
	src/web_gpu.h src/web_gpu.cpp
	src/gui_device.h src/gui_device.cpp
	src/scene_renderer.h src/scene_renderer.cpp
	src/fluid_renderer.h src/fluid_renderer.cpp
	src/glow_renderer.h src/glow_renderer.cpp
	src/web_gl.h src/web_gl.cpp
	src/gui_device_gl.h src/gui_device_gl.cpp
	src/scene_renderer_gl.h src/scene_renderer_gl.cpp
	src/fluid_renderer_gl.h src/fluid_renderer_gl.cpp
	src/glow_renderer_gl.h src/glow_renderer_gl.cpp
	${FX_EDITOR_DIR}/editor_app.h ${FX_EDITOR_DIR}/editor_app.cpp
	${FX_EDITOR_DIR}/editor_state.h ${FX_EDITOR_DIR}/editor_state.cpp
	${FX_EDITOR_DIR}/live_commands.h ${FX_EDITOR_DIR}/live_commands.cpp
	${FX_EDITOR_DIR}/view.h
	${FX_EDITOR_DIR}/gui_host.h ${FX_EDITOR_DIR}/gui_host.cpp
	${FX_EDITOR_DIR}/draw2d.h ${FX_EDITOR_DIR}/draw2d.cpp
	${FX_EDITOR_DIR}/file_dialog.h
	${FX_EDITOR_DIR}/text_edit.h ${FX_EDITOR_DIR}/text_edit.cpp
	${FX_EDITOR_DIR}/timeline_view.h ${FX_EDITOR_DIR}/timeline_view.cpp
	${FX_EDITOR_DIR}/toolbar_view.h ${FX_EDITOR_DIR}/toolbar_view.cpp
	${FX_EDITOR_DIR}/curve_view.h ${FX_EDITOR_DIR}/curve_view.cpp
	${FX_EDITOR_DIR}/inspector.h ${FX_EDITOR_DIR}/inspector.cpp
	${FX_EDITOR_DIR}/viewport_view.h ${FX_EDITOR_DIR}/viewport_view.cpp)
target_include_directories(fxedit PRIVATE src ${PROJECT_SOURCE_DIR}/src ${FXWEB_SHADER_OUT})
target_link_libraries(fxedit PRIVATE fxcore guilib guiplatform_common sfx::wgpu)
add_dependencies(fxedit fxweb_shaders)
# The data goes into the page's file system (fxedit.data).
target_compile_definitions(fxedit PRIVATE
	FXFORGE_NO_VULKAN
	FXWEB_GUI
	FXFORGE_DATA_DIR="/data/fx"
	GAMEGUI_DATA_DIR="/data/gui"
	FXFORGE_SAMPLES_DIR="/samples")
target_compile_options(fxedit PRIVATE ${FXWEB_PORTS} -Wall -Wextra)
target_link_options(fxedit PRIVATE ${FXWEB_PORTS}
	-sALLOW_MEMORY_GROWTH=1
	-sINITIAL_MEMORY=128MB
	-sSTACK_SIZE=2MB
	-sENVIRONMENT=web
	-sMIN_WEBGL_VERSION=2
	-sMAX_WEBGL_VERSION=2
	-sEXPORTED_RUNTIME_METHODS=ccall,UTF8ToString,stringToNewUTF8,FS
	"SHELL:--preload-file ${PROJECT_SOURCE_DIR}/data@/data/fx"
	"SHELL:--preload-file ${gamegui_SOURCE_DIR}/bin/data@/data/gui"
	"SHELL:--preload-file ${PROJECT_SOURCE_DIR}/samples@/samples")
file(GLOB_RECURSE FXEDIT_DATA CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/data/*)
list(JOIN FXEDIT_DATA ";" FXEDIT_DATA)
set_target_properties(fxedit PROPERTIES SUFFIX ".js" LINK_DEPENDS "${FXWEB_DATA};${FXEDIT_DATA}")
