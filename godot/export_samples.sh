#!/bin/sh
# Bakes FX Forge's sample effects into godot/effects for the demo project.
# Run from anywhere, after building fxtool (ninja -C build fxtool).
set -e
here=$(cd "$(dirname "$0")" && pwd)
tool="$here/../build/fxtool"
[ -x "$tool" ] || { echo "build fxtool first: ninja -C build fxtool" >&2; exit 1; }
for effect in "$here"/../samples/effects/*.fxeffect; do
	"$tool" export-godot "$effect" "$here/effects" > /dev/null
	echo "baked $(basename "$effect" .fxeffect)"
done
