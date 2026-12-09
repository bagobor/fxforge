#!/bin/sh
# Builds the browser player and puts the page together:
#   web/build.sh [BUILD_DIR] [SITE_DIR]      (defaults: build/web, BUILD_DIR/site)
# Needs Emscripten (emcmake on PATH) and Ninja. Extra arguments for CMake can
# go in FXWEB_CMAKE_ARGS, e.g. -DFETCHCONTENT_SOURCE_DIR_GLM=<path>.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
build=${1:-$root/build/web}
site=${2:-$build/site}

# shellcheck disable=SC2086
emcmake cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release ${FXWEB_CMAKE_ARGS:-}
cmake --build "$build" --target fxweb

mkdir -p "$site"
cp "$build/web/fxweb.js" "$build/web/fxweb.wasm" "$build/web/fxweb.data" "$site/"
cp "$root/web/index.html" "$site/index.html"
cp "$root/docs/fireball.png" "$site/preview.png" 2>/dev/null || true
echo "site in $site"
