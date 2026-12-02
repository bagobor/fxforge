#!/usr/bin/env python3
"""Draws the masks of the editor's distance field shapes (data/imageset/shapes_field.png).

    tools/draw_shape_masks.py <directory>

Writes circle.png and diamond.png into the directory. Then build the atlas
with gamegui's tool (fetched into the build tree by CMake):

    python3 build/_deps/gamegui-src/tools/make_distance_field.py --size 48 --spread 12 \\
        data/imageset/shapes_field.png <directory>/circle.png <directory>/diamond.png

The cells are 72 texels square (48 of shape, 12 of margin all round), packed
left to right: the circle at 0, the diamond at 72. src/editor/draw2d.cpp
names them. Needs only Python 3.
"""

import os
import struct
import sys
import zlib

UNIT = 384  # mask pixels a side: 8 for a field texel at --size 48


def write_mask(path, inside):
    """Writes a grey PNG: white where inside(x, y) holds for the pixel's centre (x, y in 0..1)."""
    scale = 1.0 / UNIT
    raw = bytearray()
    for j in range(UNIT):
        raw.append(0)
        y = (j + 0.5) * scale
        raw += bytes(255 if inside((i + 0.5) * scale, y) else 0 for i in range(UNIT))

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    with open(path, "wb") as out:
        out.write(b"\x89PNG\r\n\x1a\n")
        out.write(chunk(b"IHDR", struct.pack(">IIBBBBB", UNIT, UNIT, 8, 0, 0, 0, 0)))
        out.write(chunk(b"IDAT", zlib.compress(bytes(raw), 9)))
        out.write(chunk(b"IEND", b""))
    print(f"wrote {path}")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    write_mask(os.path.join(out, "circle.png"), lambda x, y: (x - 0.5) ** 2 + (y - 0.5) ** 2 <= 0.25)
    write_mask(os.path.join(out, "diamond.png"), lambda x, y: abs(x - 0.5) + abs(y - 0.5) <= 0.5)


if __name__ == "__main__":
    main()
