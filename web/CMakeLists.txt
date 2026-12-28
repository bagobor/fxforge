# The browser builds, made by web/build.sh with Emscripten; the root
# CMakeLists.txt comes here instead of building the editor and tools.
#   fxweb   the player (index.html): WebGPU, or WebGL 2 where the browser
#           has no WebGPU
#   fxedit  the editor (editor.html): the native editor's sources with
#           FXFORGE_NO_VULKAN, drawing through the same backends, with
#           gamegui over them

add_executable(fxweb
	src/main.cpp
	src/stage.h src/stage.cpp
	src/page.h src/page.cpp
	src/backend.h src/backend.cpp
	src/scene_plan.h src/scene_plan.cpp
	src/web_gpu.h src/web_gpu.cpp
	src/scene_renderer.h src/scene_renderer.cpp src/scene_shaders.h
	src/fluid_renderer.h src/fluid_renderer.cpp src/fluid_shaders.h
	src/web_gl.h src/web_gl.cpp
	src/scene_renderer_gl.h src/scene_renderer_gl.cpp src/scene_shaders_gl.h
	src/fluid_renderer_gl.h src/fluid_renderer_gl.cpp src/fluid_shaders_gl.h)
target_include_directories(fxweb PRIVATE src ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(fxweb PRIVATE fxcore)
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
	src/scene_renderer.h src/scene_renderer.cpp src/scene_shaders.h
	src/fluid_renderer.h src/fluid_renderer.cpp src/fluid_shaders.h
	src/web_gl.h src/web_gl.cpp
	src/gui_device_gl.h src/gui_device_gl.cpp
	src/scene_renderer_gl.h src/scene_renderer_gl.cpp src/scene_shaders_gl.h
	src/fluid_renderer_gl.h src/fluid_renderer_gl.cpp src/fluid_shaders_gl.h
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
target_include_directories(fxedit PRIVATE src ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(fxedit PRIVATE fxcore guilib guiplatform_common)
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
