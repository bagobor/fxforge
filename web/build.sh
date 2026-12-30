#!/bin/sh
# Builds the browser player and puts the page together:
#   web/build.sh [BUILD_DIR] [SITE_DIR]      (defaults: build/web, BUILD_DIR/site)
# Needs Emscripten (emcmake on PATH), Ninja and cargo. Extra arguments for CMake can
# go in FXWEB_CMAKE_ARGS, e.g. -DFETCHCONTENT_SOURCE_DIR_GLM=<path>.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
build=${1:-$root/build/web}
site=${2:-$build/site}

# shellcheck disable=SC2086
emcmake cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release ${FXWEB_CMAKE_ARGS:-}
cmake --build "$build" --target fxweb fxedit

mkdir -p "$site"
for f in fxweb fxedit; do
	cp "$build/web/$f.js" "$build/web/$f.wasm" "$build/web/$f.data" "$site/"
done
cp "$root/web/index.html" "$root/web/editor.html" "$site/"
cp "$root/docs/fireball.png" "$site/preview.png" 2>/dev/null || true
echo "site in $site"
