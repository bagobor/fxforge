# fxweb: the FX Forge player in a browser page (WebGPU, or WebGL 2 where the
# browser has no WebGPU). Built by web/build.sh with Emscripten; the root
# CMakeLists.txt comes here instead of building the editor and tools.

add_executable(fxweb
	src/main.cpp
	src/backend.h src/backend.cpp
	src/scene_plan.h src/scene_plan.cpp
	src/web_gpu.h src/web_gpu.cpp
	src/scene_renderer.h src/scene_renderer.cpp src/scene_shaders.h
	src/web_gl.h src/web_gl.cpp
	src/scene_renderer_gl.h src/scene_renderer_gl.cpp src/scene_shaders_gl.h)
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
