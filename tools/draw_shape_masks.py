#!/usr/bin/env python3
"""Draws the masks of the editor's distance field shapes (data/imageset/shapes_field.png).

    tools/draw_shape_masks.py <directory>

Writes one mask per shape into the directory, named 00_circle.png,
01_diamond.png, 02_new.png and so on, and prints the command that builds the
atlas with gamegui's tool (fetched into the build tree by CMake):

    python3 build/_deps/gamegui-src/tools/make_distance_field.py --size 48 --spread 12 \\
        data/imageset/shapes_field.png <directory>/*.png

The cells are 72 texels square (48 of shape, 12 of margin all round), packed
left to right in the order of SHAPES. src/editor/draw2d.cpp names them, and
ShapeIcon in src/editor/draw2d.h follows the icons' order. Needs only Python 3.

Icons are drawn on a 16 x 16 unit grid, y down, the way the editor drew them
with lines and triangles: strokes are centred on their path, with round ends
and joins unless they are marked butt.
"""

import math
import os
import struct
import sys
import zlib

UNIT = 384  # mask pixels a side: 8 for a field texel at --size 48
GRID = 16.0  # icon units a side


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


# ---- icon primitives, in grid units -------------------------------------------
# Each is (bounding box, test). An icon is a list of ("+", primitive) and
# ("-", primitive) steps, applied in order.

def seg(a, b, w, butt=False):
    """A stroke from a to b, w wide."""
    (ax, ay), (bx, by) = a, b
    dx, dy = bx - ax, by - ay
    ll = dx * dx + dy * dy
    h = w * 0.5

    def test(x, y):
        t = ((x - ax) * dx + (y - ay) * dy) / ll
        if butt and (t < 0.0 or t > 1.0):
            return False
        t = min(max(t, 0.0), 1.0)
        return math.hypot(x - ax - t * dx, y - ay - t * dy) <= h
    return (min(ax, bx) - h, min(ay, by) - h, max(ax, bx) + h, max(ay, by) + h), test


def path(pts, w):
    return [seg(pts[i], pts[i + 1], w) for i in range(len(pts) - 1)]


def tri(a, b, c):
    def side(p, q, x, y):
        return (q[0] - p[0]) * (y - p[1]) - (q[1] - p[1]) * (x - p[0])

    def test(x, y):
        s1, s2, s3 = side(a, b, x, y), side(b, c, x, y), side(c, a, x, y)
        return (s1 >= 0 and s2 >= 0 and s3 >= 0) or (s1 <= 0 and s2 <= 0 and s3 <= 0)
    xs, ys = (a[0], b[0], c[0]), (a[1], b[1], c[1])
    return (min(xs), min(ys), max(xs), max(ys)), test


def rect(x0, y0, x1, y1, r=0.0):
    def test(x, y):
        if not (x0 <= x <= x1 and y0 <= y <= y1):
            return False
        cx = min(max(x, x0 + r), x1 - r)
        cy = min(max(y, y0 + r), y1 - r)
        return (x - cx) ** 2 + (y - cy) ** 2 <= r * r
    return (x0, y0, x1, y1), test


def disc(cx, cy, r):
    return (cx - r, cy - r, cx + r, cy + r), lambda x, y: (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def ring(cx, cy, r, w):
    """A circle stroked w wide, centred on radius r."""
    h = w * 0.5
    return (cx - r - h, cy - r - h, cx + r + h, cy + r + h), lambda x, y: abs(math.hypot(x - cx, y - cy) - r) <= h


def frame(x0, y0, x1, y1, w):
    """A box outline w wide, inside the box (as Painter::frame)."""
    outer, inner = rect(x0, y0, x1, y1)[1], rect(x0 + w, y0 + w, x1 - w, y1 - w)[1]
    return (x0, y0, x1, y1), lambda x, y: outer(x, y) and not inner(x, y)


def arc_points(cx, cy, rx, ry, a0, a1, n):
    """Points along an ellipse from a0 to a1 degrees (y down: clockwise on screen)."""
    out = []
    for i in range(n + 1):
        a = math.radians(a0 + (a1 - a0) * i / n)
        out.append((cx + math.cos(a) * rx, cy + math.sin(a) * ry))
    return out


def add(*prims):
    out = []
    for p in prims:
        out += [("+", q) for q in (p if isinstance(p, list) else [p])]
    return out


def make_inside(steps):
    def inside(u, v):
        x, y = u * GRID, v * GRID
        hit = False
        for op, ((x0, y0, x1, y1), test) in steps:
            if (op == "+") == hit:
                continue        # adding to a hit, or cutting from a miss, changes nothing
            if x0 <= x <= x1 and y0 <= y <= y1 and test(x, y):
                hit = op == "+"
        return hit
    return inside


# ---- the icons -------------------------------------------------------------------

def four_arrows(c, l):
    """Four arrows from c, each l long (the Move and Pan icons)."""
    h = 2.5
    steps = add(seg((c[0] - (l - 1), c[1]), (c[0] + (l - 1), c[1]), 1.5, butt=True),
                seg((c[0], c[1] - (l - 1)), (c[0], c[1] + (l - 1)), 1.5, butt=True))
    for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        sx, sy = -dy, dx
        tip = (c[0] + dx * (l + 1), c[1] + dy * (l + 1))
        bx, by = c[0] + dx * (l - h), c[1] + dy * (l - h)
        steps += add(tri(tip, (bx + sx * h, by + sy * h), (bx - sx * h, by - sy * h)))
    return steps


def arrow_head(tip, d, h):
    sx, sy = -d[1], d[0]
    bx, by = tip[0] - d[0] * h * 1.3, tip[1] - d[1] * h * 1.3
    return tri(tip, (bx + sx * h, by + sy * h), (bx - sx * h, by - sy * h))


def turn_arrow(mirror):
    """Undo (and mirrored, redo): along the top, round the right, back along the bottom."""
    X = (lambda x: GRID - x) if mirror else (lambda x: x)
    pts = [(X(5.0), 4.5)]
    pts += [(X(x), y) for x, y in arc_points(9.5, 8.5, 4.0, 4.0, -90.0, 90.0, 24)]
    pts.append((X(5.0), 12.5))
    return add(path(pts, 1.5), tri((X(1.0), 4.5), (X(5.5), 1.0), (X(5.5), 8.0)))


C = (8.0, 8.0)   # the centre of the grid: the viewport's icons are drawn about it


def rotate_icon():
    r, a1 = 4.8, 315.0
    a = math.radians(a1)
    end = (C[0] + math.cos(a) * r, C[1] + math.sin(a) * r)
    d = (-math.sin(a), math.cos(a))
    tip = (end[0] + d[0] * 1.5, end[1] + d[1] * 1.5)
    return add(path(arc_points(C[0], C[1], r, r, 15.0, a1 - 14.0, 28), 1.6), arrow_head(tip, d, 3.0))


def scale_icon():
    x, y = C
    k = 1.0 / math.sqrt(2.0)
    return add(rect(x - 5.5, y + 0.5, x - 0.5, y + 5.5),
               seg((x - 0.5, y + 0.5), (x + 3.2, y - 3.2), 1.5),
               arrow_head((x + 5.0, y - 5.0), (k, -k), 2.6),
               path([(x - 5.5, y - 1.5), (x - 5.5, y - 5.5), (x - 1.5, y - 5.5)], 1.0),
               path([(x + 1.5, y + 5.5), (x + 5.5, y + 5.5), (x + 5.5, y + 1.5)], 1.0))


def world_icon():
    x, y = C
    return add(ring(x, y, 5.5, 1.25),
               path(arc_points(x, y, 2.4, 5.5, -90.0, 270.0, 48), 1.0),
               seg((x - 5.5, y), (x + 5.5, y), 1.0))


def local_icon():
    x, y = C
    v = [(0.0, -5.5), (4.8, -2.75), (4.8, 2.75), (0.0, 5.5), (-4.8, 2.75), (-4.8, -2.75)]
    v = [(x + a, y + b) for a, b in v]
    return add(path(v + [v[0]], 1.25), [seg(C, v[i], 1.0) for i in (1, 3, 5)])


def snap_icon():
    x, y = C
    return add(path(arc_points(x, y + 0.5, 4.0, 4.0, 0.0, 180.0, 24), 2.5),
               seg((x - 4.0, y + 0.5), (x - 4.0, y - 2.5), 2.5, butt=True),
               seg((x + 4.0, y + 0.5), (x + 4.0, y - 2.5), 2.5, butt=True),
               rect(x - 5.25, y - 5.5, x - 2.75, y - 3.5),
               rect(x + 2.75, y - 5.5, x + 5.25, y - 3.5))


def zoom_icon():
    x, y = C[0] - 1.5, C[1] - 1.5
    # the handle stops at the lens
    return add(ring(x, y, 4.0, 1.5), seg((C[0] + 1.5, C[1] + 1.5), (C[0] + 5.5, C[1] + 5.5), 2.0, butt=True)) + \
        [("-", disc(x, y, 3.25))]


tray = path([(2.0, 9.5), (2.0, 14.0), (14.0, 14.0), (14.0, 9.5)], 1.5)

# name, steps; the icons' order is ShapeIcon's in src/editor/draw2d.h
ICONS = [
    ("new", add(path([(3.5, 1.5), (10.0, 1.5), (13.5, 5.0), (13.5, 14.5), (3.5, 14.5), (3.5, 1.5)], 1.5),
                path([(10.0, 1.5), (10.0, 5.0), (13.5, 5.0)], 1.5))),
    ("open", add(path([(1.5, 3.0), (6.0, 3.0), (7.5, 4.5), (14.5, 4.5), (14.5, 13.5), (1.5, 13.5), (1.5, 3.0)], 1.5),
                 seg((1.5, 7.0), (14.5, 7.0), 1.5))),
    ("save", add(path([(2.0, 2.0), (11.5, 2.0), (14.0, 4.5), (14.0, 14.0), (2.0, 14.0), (2.0, 2.0)], 1.5),
                 rect(5.0, 2.0, 10.5, 6.0), frame(4.5, 9.0, 11.5, 14.0, 1.5))),
    ("undo", turn_arrow(False)),
    ("redo", turn_arrow(True)),
    ("play", add(tri((4.0, 2.0), (14.0, 8.0), (4.0, 14.0)))),
    ("pause", add(rect(3.5, 2.0, 6.5, 14.0, 1.0), rect(9.5, 2.0, 12.5, 14.0, 1.0))),
    ("stop", add(rect(3.0, 3.0, 13.0, 13.0, 1.5))),
    ("next", add(tri((2.5, 2.5), (11.0, 8.0), (2.5, 13.5)), rect(11.5, 2.5, 14.0, 13.5, 0.75))),
    ("add", add(seg((8.0, 2.0), (8.0, 14.0), 2.0, butt=True), seg((2.0, 8.0), (14.0, 8.0), 2.0, butt=True))),
    ("duplicate", add(frame(1.5, 1.5, 10.5, 10.5, 1.5)) + [("-", rect(5.5, 5.5, 14.5, 14.5))] +
                  add(frame(5.5, 5.5, 14.5, 14.5, 1.5))),
    ("delete", add(seg((1.5, 4.0), (14.5, 4.0), 1.5),
                   path([(6.0, 4.0), (6.0, 1.5), (10.0, 1.5), (10.0, 4.0)], 1.5),
                   path([(3.5, 4.0), (4.5, 14.5), (11.5, 14.5), (12.5, 4.0)], 1.5),
                   seg((6.75, 7.0), (6.75, 12.0), 1.0), seg((9.25, 7.0), (9.25, 12.0), 1.0))),
    ("bake", add(seg((8.0, 1.0), (8.0, 7.5), 1.5), tri((4.0, 6.5), (12.0, 6.5), (8.0, 11.0)), tray)),
    ("unbake", add(seg((8.0, 5.0), (8.0, 11.5), 1.5), tri((4.0, 5.5), (12.0, 5.5), (8.0, 1.0)), tray)),
    ("export", add(path([(8.5, 2.5), (2.5, 2.5), (2.5, 13.5), (8.5, 13.5)], 1.5),
                   seg((6.0, 8.0), (11.0, 8.0), 1.5), tri((10.5, 4.5), (15.0, 8.0), (10.5, 11.5)))),
    ("move", four_arrows(C, 5.5)),
    ("rotate", rotate_icon()),
    ("scale", scale_icon()),
    ("world", world_icon()),
    ("local", local_icon()),
    ("snap", snap_icon()),
    ("zoom", zoom_icon()),
    ("pan", four_arrows(C, 6.0)),
]

SHAPES = [
    ("circle", lambda x, y: (x - 0.5) ** 2 + (y - 0.5) ** 2 <= 0.25),
    ("diamond", lambda x, y: abs(x - 0.5) + abs(y - 0.5) <= 0.5),
] + [(name, make_inside(steps)) for name, steps in ICONS]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    paths = []
    for i, (name, inside) in enumerate(SHAPES):
        paths.append(os.path.join(out, f"{i:02d}_{name}.png"))
        write_mask(paths[-1], inside)
    print("python3 build/_deps/gamegui-src/tools/make_distance_field.py --size 48 --spread 12 "
          "data/imageset/shapes_field.png " + " ".join(paths))


if __name__ == "__main__":
    main()
