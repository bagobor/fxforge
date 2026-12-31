#!/usr/bin/env python3
"""Generates FX Forge's sample assets: glTF models (.glb), sounds (.wav) and
effects (.fxeffect). Pure Python 3, no packages; the output is deterministic.

    python3 tools/gen_samples.py [samples-dir]
"""
import json
import math
import os
import random
import struct
import zlib
import sys
import wave

import decal_maps

ROOT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "samples")

FLOAT, USHORT, UINT = 5126, 5123, 5125
ARRAY_BUFFER, ELEMENT_ARRAY_BUFFER = 34962, 34963


# ---------------------------------------------------------------------------
# glTF writer
# ---------------------------------------------------------------------------
class Gltf:
    def __init__(self):
        self.bin = bytearray()
        self.j = {
            "asset": {"version": "2.0", "generator": "fxforge gen_samples.py"},
            "scene": 0, "scenes": [{"nodes": []}],
            "buffers": [], "bufferViews": [], "accessors": [],
            "meshes": [], "nodes": [], "materials": [],
        }

    def view(self, data, target=None):
        while len(self.bin) % 4:
            self.bin.append(0)
        v = {"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data)}
        if target:
            v["target"] = target
        self.bin += data
        self.j["bufferViews"].append(v)
        return len(self.j["bufferViews"]) - 1

    def accessor(self, rows, ctype, atype, target=None, minmax=False):
        """rows: list of tuples (or scalars)."""
        rows = [r if isinstance(r, (tuple, list)) else (r,) for r in rows]
        fmt = {FLOAT: "f", USHORT: "H", UINT: "I"}[ctype]
        data = b"".join(struct.pack("<" + fmt * len(r), *r) for r in rows)
        a = {"bufferView": self.view(data, target), "componentType": ctype, "count": len(rows), "type": atype}
        if minmax:
            n = len(rows[0])
            a["min"] = [min(r[i] for r in rows) for i in range(n)]
            a["max"] = [max(r[i] for r in rows) for i in range(n)]
        self.j["accessors"].append(a)
        return len(self.j["accessors"]) - 1

    def material(self, name, color, emissive=(0, 0, 0), double_sided=False, blend=False):
        m = {"name": name, "pbrMetallicRoughness": {"baseColorFactor": list(color), "metallicFactor": 0.0,
                                                     "roughnessFactor": 0.6},
             "emissiveFactor": list(emissive), "doubleSided": double_sided}
        if blend:
            m["alphaMode"] = "BLEND"
        self.j["materials"].append(m)
        return len(self.j["materials"]) - 1

    def mesh(self, name, positions, normals, uvs, indices, material, joints=None, weights=None):
        attrs = {
            "POSITION": self.accessor(positions, FLOAT, "VEC3", ARRAY_BUFFER, minmax=True),
            "NORMAL": self.accessor(normals, FLOAT, "VEC3", ARRAY_BUFFER),
            "TEXCOORD_0": self.accessor(uvs, FLOAT, "VEC2", ARRAY_BUFFER),
        }
        if joints:
            attrs["JOINTS_0"] = self.accessor(joints, USHORT, "VEC4", ARRAY_BUFFER)
            attrs["WEIGHTS_0"] = self.accessor(weights, FLOAT, "VEC4", ARRAY_BUFFER)
        prim = {"attributes": attrs, "indices": self.accessor(indices, UINT, "SCALAR", ELEMENT_ARRAY_BUFFER),
                "material": material}
        self.j["meshes"].append({"name": name, "primitives": [prim]})
        return len(self.j["meshes"]) - 1

    def node(self, name, parent=None, **kw):
        n = {"name": name}
        n.update({k: v for k, v in kw.items() if v is not None})
        self.j["nodes"].append(n)
        idx = len(self.j["nodes"]) - 1
        if parent is None:
            self.j["scenes"][0]["nodes"].append(idx)
        else:
            self.j["nodes"][parent].setdefault("children", []).append(idx)
        return idx

    def animation(self, name, channels):
        """channels: list of (node, path, times, values, interpolation)."""
        anim = {"name": name, "samplers": [], "channels": []}
        for node, path, times, values, interp in channels:
            atype = "VEC4" if path == "rotation" else "VEC3"
            inp = self.accessor(times, FLOAT, "SCALAR", minmax=True)
            out = self.accessor(values, FLOAT, atype)
            anim["samplers"].append({"input": inp, "output": out, "interpolation": interp})
            anim["channels"].append({"sampler": len(anim["samplers"]) - 1, "target": {"node": node, "path": path}})
        self.j.setdefault("animations", []).append(anim)

    def save(self, path):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.j["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(self.j, separators=(",", ":")).encode()
        while len(js) % 4:
            js += b" "
        out = struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(self.bin))
        out += struct.pack("<II", len(js), 0x4E4F534A) + js
        out += struct.pack("<II", len(self.bin), 0x004E4942) + bytes(self.bin)
        with open(path, "wb") as f:
            f.write(out)


def quat_axis(axis, deg):
    s = math.sin(math.radians(deg) / 2)
    n = math.sqrt(sum(a * a for a in axis))
    return (axis[0] / n * s, axis[1] / n * s, axis[2] / n * s, math.cos(math.radians(deg) / 2))


def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def norm(a):
    l = math.sqrt(sum(x * x for x in a)) or 1.0
    return tuple(x / l for x in a)


def flat_mesh(tris):
    """Triangles of 3 points -> flat-shaded positions, normals, uvs, indices."""
    pos, nrm, uv, idx = [], [], [], []
    for a, b, c in tris:
        n = norm(cross(sub(b, a), sub(c, a)))
        for p, t in ((a, (0, 0)), (b, (1, 0)), (c, (0.5, 1))):
            idx.append(len(pos))
            pos.append(p)
            nrm.append(n)
            uv.append(t)
    return pos, nrm, uv, idx


# ---------------------------------------------------------------------------
# Models
# ---------------------------------------------------------------------------
def crystal(path):
    g = Gltf()
    sides = 6
    r, y0, y1, top, bottom = 0.3, 0.0, 0.55, 1.15, -0.35
    ring = lambda y, k: (r * math.cos(2 * math.pi * k / sides), y, r * math.sin(2 * math.pi * k / sides))
    tris = []
    for k in range(sides):
        a0, a1 = ring(y0, k), ring(y0, k + 1)
        b0, b1 = ring(y1, k), ring(y1, k + 1)
        tris += [(a0, b0, b1), (a0, b1, a1)]          # prism side
        tris += [(b0, (0, top, 0), b1)]                 # upper point
        tris += [(a0, a1, (0, bottom, 0))]              # lower point
    # outward winding: flip triangles whose normal points inwards
    fixed = []
    for a, b, c in tris:
        n = cross(sub(b, a), sub(c, a))
        centre = tuple((a[i] + b[i] + c[i]) / 3 for i in range(3))
        out = (centre[0], centre[1] - 0.4, centre[2])
        fixed.append((a, b, c) if sum(n[i] * out[i] for i in range(3)) >= 0 else (a, c, b))
    pos, nrm, uv, idx = flat_mesh(fixed)
    mat = g.material("crystal", (0.45, 0.8, 1.0, 1.0), emissive=(0.15, 0.45, 1.0))
    mesh = g.mesh("crystal", pos, nrm, uv, idx, mat)
    root = g.node("cluster")
    g.node("crystal_main", root, mesh=mesh, scale=[1.0, 1.0, 1.0])
    g.node("crystal_left", root, mesh=mesh, translation=[-0.32, -0.05, 0.1],
           rotation=list(quat_axis((0, 0, 1), 28)), scale=[0.55, 0.55, 0.55])
    g.node("crystal_right", root, mesh=mesh, translation=[0.3, -0.05, -0.12],
           rotation=list(quat_axis((0.2, 0, -1), 24)), scale=[0.65, 0.65, 0.65])
    times = [i * 0.5 for i in range(9)]
    g.animation("spin", [(root, "rotation", times, [quat_axis((0, 1, 0), 45 * i) for i in range(9)], "LINEAR")])
    pt = [0.0, 0.25, 0.5, 0.75, 1.0]
    ps = [(1, 1, 1), (1.12, 0.92, 1.12), (1, 1, 1), (0.94, 1.08, 0.94), (1, 1, 1)]
    g.animation("pulse", [(root, "scale", pt, ps, "LINEAR")])
    g.save(path)


def shockwave(path):
    g = Gltf()
    seg, r0, r1 = 64, 0.82, 1.0
    pos, nrm, uv, idx = [], [], [], []
    for k in range(seg + 1):
        a = 2 * math.pi * k / seg
        for j, r in enumerate((r0, r1)):
            pos.append((r * math.cos(a), 0.0, r * math.sin(a)))
            nrm.append((0, 1, 0))
            uv.append((k / seg, j))
    for k in range(seg):
        i = 2 * k
        idx += [i, i + 1, i + 3, i, i + 3, i + 2]
    mat = g.material("shock", (1.0, 0.85, 0.55, 0.9), emissive=(1.0, 0.6, 0.2), double_sided=True, blend=True)
    mesh = g.mesh("ring", pos, nrm, uv, idx, mat)
    ring = g.node("shockwave", mesh=mesh)
    t = [0.0, 0.15, 0.6]
    g.animation("expand", [(ring, "scale", t, [(0.15, 1, 0.15), (1.4, 1, 1.4), (2.6, 1, 2.6)], "LINEAR")])
    g.save(path)


def shard(path):
    """A small stretched octahedron, about one unit long: a mesh to use as a particle."""
    g = Gltf()
    r, h = 0.3, 0.5
    top, bottom = (0, h, 0), (0, -h, 0)
    ring = [(r * math.cos(math.pi * k / 2), 0.0, r * math.sin(math.pi * k / 2)) for k in range(4)]
    tris = []
    for k in range(4):
        a, b = ring[k], ring[(k + 1) % 4]
        tris += [(a, top, b), (b, bottom, a)]
    pos, nrm, uv, idx = flat_mesh(tris)
    mat = g.material("shard", (0.95, 0.72, 0.4, 1.0))
    g.node("shard", mesh=g.mesh("shard", pos, nrm, uv, idx, mat))
    g.save(path)


def sphere(g, name, r, mat, seg=48, rings=24):
    """A sphere node with smooth normals; its texture runs from the top (v 0) to the bottom."""
    pos, nrm, uv, idx = [], [], [], []
    for j in range(rings + 1):
        v = j / rings
        phi = math.pi * v
        for k in range(seg + 1):
            u = k / seg
            theta = 2 * math.pi * u
            n = (math.sin(phi) * math.cos(theta), math.cos(phi), math.sin(phi) * math.sin(theta))
            pos.append((n[0] * r, n[1] * r, n[2] * r))
            nrm.append(n)
            uv.append((u, v))
    for j in range(rings):
        for k in range(seg):
            i = j * (seg + 1) + k
            idx += [i, i + 1, i + seg + 2, i, i + seg + 2, i + seg + 1]
    g.node(name, mesh=g.mesh(name, pos, nrm, uv, idx, mat))


def orb(path):
    """A sphere of radius 0.5 with smooth normals."""
    g = Gltf()
    sphere(g, "orb", 0.5, g.material("orb", (0.16, 0.2, 0.34, 1.0), emissive=(0.02, 0.05, 0.12)), 32, 16)
    g.save(path)


def lathe(g, name, profile, mat, seg=48):
    """A mesh turned round Y from (radius, height) points; the outside is to the right of the way they run."""
    pos, nrm, uv, idx = [], [], [], []
    for (r0, y0), (r1, y1) in zip(profile, profile[1:]):
        n = norm((y0 - y1, r1 - r0, 0))
        base = len(pos)
        for k in range(seg + 1):
            a = 2 * math.pi * k / seg
            c, s = math.cos(a), math.sin(a)
            for r, y, v in ((r0, y0, 0.0), (r1, y1, 1.0)):
                pos.append((r * c, y, r * s))
                nrm.append((-n[0] * c, -n[1], -n[0] * s))
                uv.append((k / seg, v))
        for k in range(seg):
            i = base + 2 * k
            idx += [i, i + 2, i + 3, i, i + 3, i + 1]
    return g.mesh(name, pos, nrm, uv, idx, mat)


def brazier(path):
    """An iron bowl on a foot, 0.34 high, its mouth 0.36 across the radius."""
    g = Gltf()
    iron = g.material("iron", (0.13, 0.125, 0.13, 1.0), double_sided=True)
    g.node("brazier", mesh=lathe(g, "brazier", [
        (0.0, 0.16), (0.16, 0.17), (0.28, 0.24), (0.325, 0.325), (0.345, 0.34), (0.385, 0.34), (0.395, 0.325),
        (0.385, 0.305), (0.36, 0.3), (0.32, 0.2), (0.2, 0.115), (0.09, 0.095), (0.07, 0.07), (0.09, 0.045),
        (0.22, 0.03), (0.24, 0.015), (0.24, 0.0)], iron))
    g.save(path)


def coals(path):
    """A heap of lumps for the brazier: dark on top, glowing in between."""
    g = Gltf()
    rnd = random.Random(4)
    dark = g.material("coal", (0.05, 0.04, 0.04, 1.0), emissive=(0.10, 0.015, 0.002))
    hot = g.material("hot coal", (0.2, 0.05, 0.02, 1.0), emissive=(1.0, 0.3, 0.05))
    lumps = {dark: [], hot: []}
    for k in range(46):
        r = 0.27 * math.sqrt((k + 0.5) / 46)
        a = k * 2.39996
        size = rnd.uniform(0.04, 0.062)
        centre = (r * math.cos(a), 0.235 + 0.035 * (1 - r / 0.27) + rnd.uniform(-0.012, 0.012), r * math.sin(a))
        dirs = [(1, 0, 0), (0, 0, 1), (-1, 0, 0), (0, 0, -1)]
        turn, tilt = rnd.uniform(0, 6.28), rnd.uniform(-0.5, 0.5)

        def corner(d):
            s = size * rnd.uniform(0.75, 1.15)
            x, y, z = d[0] * math.cos(turn) - d[2] * math.sin(turn), d[1], d[0] * math.sin(turn) + d[2] * math.cos(turn)
            x, y = x * math.cos(tilt) - y * math.sin(tilt), x * math.sin(tilt) + y * math.cos(tilt)
            return (centre[0] + x * s, centre[1] + y * s * 0.8, centre[2] + z * s)
        ring, top, bottom = [corner(d) for d in dirs], corner((0, 1, 0)), corner((0, -1, 0))
        out = lumps[hot if rnd.random() < 0.45 else dark]
        for i in range(4):
            p, q = ring[i], ring[(i + 1) % 4]
            out += [(p, top, q), (q, bottom, p)]
    for mat, name in ((dark, "dark"), (hot, "hot")):
        pos, nrm, uv, idx = flat_mesh(lumps[mat])
        g.node(name, mesh=g.mesh(name, pos, nrm, uv, idx, mat))
    g.save(path)


def png(width, height, texel):
    """An RGBA PNG; texel(x, y) gives four numbers in 0..1."""
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        for x in range(width):
            raw += bytes(int(min(max(c, 0.0), 1.0) * 255 + 0.5) for c in texel(x, y))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def orb_heat(path):
    """The glow of an orb heated from below: a shell to add over orb.glb, hottest at the bottom."""
    g = Gltf()

    def texel(x, y):
        v = (y + 0.5) / 64
        a = 2 * math.pi * x / 64
        # uneven, and the same at both ends of the seam
        v += 0.035 * math.sin(3 * a + 1.0) + 0.02 * math.sin(7 * a + 2.5)
        h = min(max((v - 0.15) / 0.85, 0.0), 1.0)
        return (h ** 1.6, 0.5 * h ** 2.3, 0.14 * h ** 3.5, 1.0)
    img = g.view(png(64, 64, texel))
    g.j["images"] = [{"bufferView": img, "mimeType": "image/png"}]
    g.j["textures"] = [{"source": 0}]
    mat = g.material("heat", (1, 1, 1, 1))
    g.j["materials"][mat]["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
    sphere(g, "heat", 0.503, mat)
    g.save(path)


def rock(path):
    """A lump of broken stone about one unit across, flat shaded: a mesh to use as a particle."""
    g = Gltf()
    rnd = random.Random(11)
    # planes cut from a ball: every corner of a subdivided octahedron is pulled in to the nearest cut
    cuts = []
    for k in range(13):
        y = 1 - 2 * (k + 0.5) / 13
        a = k * 2.39996
        s = math.sqrt(1 - y * y)
        n = norm((s * math.cos(a) + rnd.uniform(-0.25, 0.25), y + rnd.uniform(-0.25, 0.25),
                  s * math.sin(a) + rnd.uniform(-0.25, 0.25)))
        cuts.append((n, rnd.uniform(0.34, 0.45)))

    def place(d):
        r = 0.56
        for n, h in cuts:
            along = sum(n[i] * d[i] for i in range(3))
            if along > 1e-3:
                r = min(r, h / along)
        return (d[0] * r * 1.12, d[1] * r * 0.86, d[2] * r)
    dirs = [(1, 0, 0), (0, 0, 1), (-1, 0, 0), (0, 0, -1)]
    faces = []
    for k in range(4):
        a, b = dirs[k], dirs[(k + 1) % 4]
        faces += [(a, (0, 1, 0), b), (b, (0, -1, 0), a)]
    mid = lambda a, b: norm(tuple(a[i] + b[i] for i in range(3)))
    for _ in range(2):
        faces = [t for a, b, c in faces for ab, bc, ca in ((mid(a, b), mid(b, c), mid(c, a)),)
                 for t in ((a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca))]
    pos, nrm, uv, idx = flat_mesh([tuple(place(d) for d in f) for f in faces])
    g.node("rock", mesh=g.mesh("rock", pos, nrm, uv, idx, g.material("rock", (1.0, 1.0, 1.0, 1.0))))
    g.save(path)


def plinth(path):
    """A worn block of stone with a chipped lip, 1 x 1 x 1 on the floor."""
    g = Gltf()
    rnd = random.Random(5)
    tris = []

    def course(y0, y1, half, wear):
        n = 7
        def edge(y, inset):
            out = []
            for side in range(4):
                for k in range(n):
                    t = -1 + 2 * k / n
                    x, z = ((t, -1), (1, t), (-t, 1), (-1, -t))[side]
                    r = half - inset - rnd.uniform(0, wear)
                    out.append((x * r, y, z * r))
            return out
        low, a, b, top = edge(y0, 0.012), edge(y0 + 0.02, 0), edge(y1 - 0.03, 0), edge(y1, 0.025)
        for lo, hi in ((low, a), (a, b), (b, top)):
            for k in range(len(lo)):
                j = (k + 1) % len(lo)
                tris.extend([(lo[k], hi[k], hi[j]), (lo[k], hi[j], lo[j])])
        for k in range(len(top)):
            tris.append((top[k], (0, y1, 0), top[(k + 1) % len(top)]))
    course(0.0, 0.34, 0.5, 0.012)
    course(0.34, 0.68, 0.485, 0.014)
    course(0.68, 1.0, 0.5, 0.02)
    pos, nrm, uv, idx = flat_mesh(tris)
    g.node("plinth", mesh=g.mesh("plinth", pos, nrm, uv, idx, g.material("stone", (0.2, 0.19, 0.185, 1.0))))
    g.save(path)


def box_tris(lo, hi):
    """The twelve triangles of an axis-aligned box, facing out."""
    c = [(x, y, z) for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])]
    quads = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
    return [t for a, b, d, e in quads for t in ((c[a], c[b], c[d]), (c[a], c[d], c[e]))]


def sword(path):
    """A straight sword along +X, its grip at the origin and its point at 1.3."""
    g = Gltf()
    steel, dark = [], box_tris((-0.24, -0.022, -0.022), (0.0, 0.022, 0.022))
    dark += box_tris((-0.3, -0.035, -0.035), (-0.24, 0.035, 0.035)) + box_tris((0.0, -0.03, -0.15), (0.045, 0.03, 0.15))
    # the blade: a diamond across, wide in Z, that narrows to its point
    cuts = [(0.045, 0.062), (1.05, 0.05), (1.3, 0.0)]
    ring = lambda x, w: [(x, 0.3 * w, 0.0), (x, 0.0, w), (x, -0.3 * w, 0.0), (x, 0.0, -w)]
    for (xa, wa), (xb, wb) in zip(cuts, cuts[1:]):
        a, b = ring(xa, wa), ring(xb, wb)
        for k in range(4):
            j = (k + 1) % 4
            steel.append((a[k], b[k], a[j]))
            if wb > 0:
                steel.append((a[j], b[k], b[j]))
    for name, tris, colour in (("blade", steel, (0.55, 0.6, 0.66, 1.0)), ("hilt", dark, (0.1, 0.085, 0.07, 1.0))):
        pos, nrm, uv, idx = flat_mesh(tris)
        g.node(name, mesh=g.mesh(name, pos, nrm, uv, idx, g.material(name, colour)))
    g.save(path)


def stone_circle(path):
    """A round floor of dark slabs, 1.75 across the radius with its top at 0, and six worn pillars round its back."""
    g = Gltf()
    rnd = random.Random(23)
    slabs, pillars = [], []

    def slab(r0, r1, a0, a1, top):
        gap = 0.011
        n = 5
        at = lambda r, k: a0 + gap / max(r, 0.2) + (a1 - a0 - 2 * gap / max(r, 0.2)) * k / n
        p = lambda r, k, y: (r * math.cos(at(r, k)), y, r * math.sin(at(r, k)))
        r0, r1 = r0 + gap, r1 - gap
        for k in range(n):
            a, b, c, d = p(r0, k, top), p(r1, k, top), p(r1, k + 1, top), p(r0, k + 1, top)
            slabs.extend([(a, c, b), (a, d, c)])
            for u, v in ((b, c), (d, a)):
                low = lambda q: (q[0], -0.12, q[2])
                slabs.extend([(u, v, low(v)), (u, low(v), low(u))])
        for k, flip in ((0, False), (n, True)):
            a, b = p(r0, k, top), p(r1, k, top)
            c, d = (b[0], -0.12, b[2]), (a[0], -0.12, a[2])
            slabs.extend([(a, c, d), (a, b, c)] if flip else [(a, d, c), (a, c, b)])

    for r0, r1, count, turn in ((0.0, 0.42, 6, 0.2), (0.42, 0.86, 9, 0.0), (0.86, 1.3, 14, 0.13), (1.3, 1.75, 19, 0.05)):
        for k in range(count):
            slab(r0, r1, turn + 2 * math.pi * k / count, turn + 2 * math.pi * (k + 1) / count, rnd.uniform(-0.007, 0.0))
    # what shows between them
    for k in range(48):
        a, b = 2 * math.pi * k / 48, 2 * math.pi * (k + 1) / 48
        slabs.append(((0, -0.035, 0), (1.72 * math.cos(b), -0.035, 1.72 * math.sin(b)), (1.72 * math.cos(a), -0.035, 1.72 * math.sin(a))))
    for k, height in enumerate((1.05, 1.62, 0.62, 1.75, 1.3, 0.82)):
        ang = math.radians(142 + 33 * k)
        cx, cz, turn = 1.5 * math.cos(ang), 1.5 * math.sin(ang), rnd.uniform(-0.2, 0.2) - ang
        y = 0.0
        while y < height - 0.05:
            h = min(rnd.uniform(0.26, 0.42), height - y)
            half, twist = rnd.uniform(0.125, 0.14) * (1.18 if y == 0 else 1), turn + rnd.uniform(-0.05, 0.05)
            c, s = math.cos(twist), math.sin(twist)
            tilt = rnd.uniform(0.02, 0.12) if y + h >= height - 0.05 else 0.0
            for tri in box_tris((-half, y + 0.006, -half), (half, y + h - 0.006, half)):
                pillars.append(tuple((cx + x * c - z * s, yy + (tilt * x / half if yy > y + h / 2 else 0), cz + x * s + z * c) for x, yy, z in tri))
            y += h
    for name, tris, colour in (("floor", slabs, (0.075, 0.078, 0.088, 1.0)), ("pillars", pillars, (0.12, 0.118, 0.122, 1.0))):
        pos, nrm, uv, idx = flat_mesh(tris)
        g.node(name, mesh=g.mesh(name, pos, nrm, uv, idx, g.material(name, colour)))
    g.save(path)


def wall(path):
    """A concrete wall of three slabs on a kerb, 4.4 wide and 1.9 high; its face is at z = 0."""
    g = Gltf()
    slab, kerb = [], []
    for k in (-1, 0, 1):
        a, b = 1.46 * k - 0.725, 1.46 * k + 0.725
        slab += box_tris((a, 0.0, -0.22), (b, 1.9, 0.0))
    slab += box_tris((-2.17, 0.0, -0.2), (2.17, 1.88, -0.025))  # what shows in the joints
    kerb += box_tris((-2.24, 1.9, -0.27), (2.24, 1.99, 0.04))
    for name, tris, colour in (("slabs", slab, (0.33, 0.325, 0.31, 1.0)), ("cap", kerb, (0.25, 0.245, 0.24, 1.0))):
        pos, nrm, uv, idx = flat_mesh(tris)
        g.node(name, mesh=g.mesh(name, pos, nrm, uv, idx, g.material(name, colour)))
    g.save(path)


def floor(path):
    """A concrete slab, 6 x 4.6, its top at 0.04."""
    g = Gltf()
    pos, nrm, uv, idx = flat_mesh(box_tris((-3.0, 0.004, -2.3), (3.0, 0.04, 2.3)))
    g.node("floor", mesh=g.mesh("floor", pos, nrm, uv, idx, g.material("concrete", (0.15, 0.15, 0.148, 1.0))))
    g.save(path)


def tank(path):
    """The frame of a glass tank, 1.6 x 0.9 inside and 0.95 high: a plate, posts and a rim."""
    g = Gltf()
    x, z, t, top = 0.8, 0.45, 0.035, 0.95
    tris = box_tris((-x - 0.07, -0.05, -z - 0.07), (x + 0.07, -0.004, z + 0.07))
    for sx in (-1, 1):
        for sz in (-1, 1):
            a, b = sx * (x + 0.005), sz * (z + 0.005)
            tris += box_tris((min(a, a + sx * t), -0.004, min(b, b + sz * t)),
                             (max(a, a + sx * t), top, max(b, b + sz * t)))
    for s in (-1, 1):
        a, b = s * (z + 0.005), s * (x + 0.005)
        tris += box_tris((-x - 0.04, top, min(a, a + s * t)), (x + 0.04, top + t, max(a, a + s * t)))
        tris += box_tris((min(b, b + s * t), top, -z - 0.005), (max(b, b + s * t), top + t, z + 0.005))
    pos, nrm, uv, idx = flat_mesh(tris)
    g.node("tank", mesh=g.mesh("tank", pos, nrm, uv, idx, g.material("steel", (0.16, 0.17, 0.18, 1.0))))
    g.save(path)


def tank_glass(path):
    """The four panes of tank.glb, for a mesh track with `glass`."""
    g = Gltf()
    x, z, t, top = 0.8, 0.45, 0.02, 0.95
    tris = []
    for s in (-1, 1):
        a, b = s * (z + 0.01), s * (x + 0.01)
        tris += box_tris((-x, 0.0, min(a, a + s * t)), (x, top, max(a, a + s * t)))
        tris += box_tris((min(b, b + s * t), 0.0, -z), (max(b, b + s * t), top, z))
    pos, nrm, uv, idx = flat_mesh(tris)
    g.node("panes", mesh=g.mesh("panes", pos, nrm, uv, idx, g.material("glass", (0.8, 0.92, 0.95, 1.0))))
    g.save(path)


def spout(path):
    """A standing copper pipe, 1.75 high, that bends over and ends in a mouth at the origin, facing 22 degrees down from +X."""
    g = Gltf()
    down, bend, reach = math.radians(22), 0.34, 0.16
    # the middle line, back from the mouth: straight, round the bend, down to the floor
    out = (math.cos(down), -math.sin(down))
    top = (-reach * out[0], -reach * out[1])
    hub = (top[0] - bend * math.sin(down), top[1] - bend * math.cos(down))
    foot = hub[0] - bend
    line = [((foot, -1.75), (0, 1)), ((foot, hub[1]), (0, 1))]
    for k in range(1, 17):
        a = (math.pi / 2 + down) * k / 16
        line.append(((hub[0] - bend * math.cos(a), hub[1] + bend * math.sin(a)), (math.sin(a), math.cos(a))))
    seg, pos, nrm, uv, idx = 32, [], [], [], []

    def skin(rings):
        """Joins rings (centre, direction, radius) in turn; the outside is to the left of the way they run."""
        for (p0, d0, r0), (p1, d1, r1) in zip(rings, rings[1:]):
            step = (p1[0] - p0[0]) * d0[0] + (p1[1] - p0[1]) * d0[1]
            flat = norm((step, r0 - r1, 0))
            base = len(pos)
            for k in range(seg + 1):
                a = 2 * math.pi * k / seg
                for p, d, r in ((p0, d0, r0), (p1, d1, r1)):
                    n = (-d[1] * math.cos(a), d[0] * math.cos(a), math.sin(a))
                    pos.append((p[0] + n[0] * r, p[1] + n[1] * r, n[2] * r))
                    nrm.append((n[0] * flat[0] + d[0] * flat[1], n[1] * flat[0] + d[1] * flat[1], n[2] * flat[0]))
                    uv.append((k / seg, 0.0))
            for k in range(seg):
                i = base + 2 * k
                idx.extend([i, i + 2, i + 3, i, i + 3, i + 1])
    at = lambda s: (out[0] * s, out[1] * s)
    skin([(p, d, 0.145) for p, d in line] + [(at(-0.08), out, 0.145), (at(-0.08), out, 0.172), (at(0.0), out, 0.172),
                                             (at(0.0), out, 0.135), (at(-0.3), out, 0.13)])
    for y, r in ((-1.75, 0.26), (-0.95, 0.178)):
        skin([((foot, y), (0, 1), 0.14), ((foot, y), (0, 1), r), ((foot, y + 0.05), (0, 1), r),
              ((foot, y + 0.05), (0, 1), 0.14)])
    g.node("spout", mesh=g.mesh("spout", pos, nrm, uv, idx,
                                g.material("copper", (0.42, 0.19, 0.11, 1.0), double_sided=True)))
    g.save(path)


def tentacle(path):
    g = Gltf()
    joints_n, height, rings, sides = 5, 2.0, 24, 10
    seg = height / (joints_n - 1)
    pos, nrm, uv, idx, jnt, wgt = [], [], [], [], [], []
    for i in range(rings + 1):
        y = height * i / rings
        r = 0.16 * (1 - y / height) + 0.025
        f = min(y / seg, joints_n - 1 - 1e-6)
        j0 = int(f)
        w1 = f - j0
        for k in range(sides + 1):
            a = 2 * math.pi * k / sides
            pos.append((r * math.cos(a), y, r * math.sin(a)))
            nrm.append((math.cos(a), 0.08, math.sin(a)))
            uv.append((k / sides, y / height))
            jnt.append((j0, min(j0 + 1, joints_n - 1), 0, 0))
            wgt.append((1 - w1, w1, 0, 0))
    for i in range(rings):
        for k in range(sides):
            a = i * (sides + 1) + k
            b = a + sides + 1
            idx += [a, b, a + 1, a + 1, b, b + 1]
    tip = len(pos)
    pos.append((0, height + 0.05, 0))
    nrm.append((0, 1, 0))
    uv.append((0.5, 1))
    jnt.append((joints_n - 1, 0, 0, 0))
    wgt.append((1, 0, 0, 0))
    top = rings * (sides + 1)
    for k in range(sides):
        idx += [top + k, tip, top + k + 1]
    mat = g.material("tentacle", (0.55, 0.25, 0.75, 1.0), emissive=(0.12, 0.02, 0.2))
    mesh = g.mesh("tentacle", pos, nrm, uv, idx, mat, jnt, wgt)

    root = g.node("tentacle_root")
    jn = []
    parent = root
    for j in range(joints_n):
        jn.append(g.node("joint%d" % j, parent, translation=[0, 0 if j == 0 else seg, 0]))
        parent = jn[-1]
    ibm = []
    for j in range(joints_n):
        ibm.append((1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -seg * j, 0, 1))
    inv = g.accessor(ibm, FLOAT, "MAT4")
    g.j["skins"] = [{"joints": jn, "inverseBindMatrices": inv, "skeleton": jn[0]}]
    g.node("tentacle_mesh", root, mesh=mesh, skin=0)

    times = [i * 0.125 for i in range(17)]
    wave_ch = []
    for j in range(1, joints_n):
        vals = [quat_axis((0, 0, 1), 22 * math.sin(2 * math.pi * t / 2.0 - j * 0.9)) for t in times]
        wave_ch.append((jn[j], "rotation", times, vals, "LINEAR"))
    g.animation("wave", wave_ch)
    ct = [0.0, 0.5, 1.0, 1.5]
    curl_ch = []
    for j in range(1, joints_n):
        amt = [0, 38, 38, 0]
        curl_ch.append((jn[j], "rotation", ct, [quat_axis((1, 0, 0.3), a) for a in amt], "LINEAR"))
    g.animation("curl", curl_ch)
    g.save(path)


# ---------------------------------------------------------------------------
# Sounds
# ---------------------------------------------------------------------------
RATE = 44100


def write_wav(path, samples):
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        peak = max(1e-6, max(abs(s) for s in samples))
        scale = 0.85 / peak
        w.writeframes(b"".join(struct.pack("<h", int(max(-1, min(1, s * scale)) * 32767)) for s in samples))


def impact(path):
    rnd = random.Random(7)
    n = int(RATE * 0.9)
    out, lp = [], 0.0
    for i in range(n):
        t = i / RATE
        thump = math.sin(2 * math.pi * (55 + 90 * math.exp(-t * 18)) * t) * math.exp(-t * 6)
        lp += (rnd.uniform(-1, 1) - lp) * 0.25
        crack = lp * math.exp(-t * 14) * 0.7
        out.append(thump + crack)
    write_wav(path, out)


def whoosh(path):
    rnd = random.Random(11)
    n = int(RATE * 1.4)
    out, lp, bp = [], 0.0, 0.0
    for i in range(n):
        t = i / RATE
        env = math.sin(math.pi * min(1.0, t / 1.4)) ** 2
        cutoff = 0.02 + 0.2 * env
        x = rnd.uniform(-1, 1)
        lp += (x - lp) * cutoff
        bp += (lp - bp) * 0.5
        out.append((lp - bp * 0.6) * env)
    write_wav(path, out)


def sparkle(path):
    rnd = random.Random(3)
    n = int(RATE * 1.2)
    out = [0.0] * n
    for _ in range(26):
        start = rnd.randint(0, n - RATE // 5)
        f = rnd.uniform(1800, 4200)
        for i in range(RATE // 5):
            t = i / RATE
            out[start + i] += math.sin(2 * math.pi * f * t) * math.exp(-t * 28) * 0.4
    write_wav(path, out)


# Fire sounds. Loops are built circularly: their filters run over the buffer
# twice and keep the second pass, so the last sample leads into the first.
def one_pole(hz):
    """The coefficient of a one-pole lowpass at `hz`."""
    return 1.0 - math.exp(-2 * math.pi * hz / RATE)


def smooth_noise(rnd, n, hz, periodic=True):
    """Random wobble in [-1, 1] that changes about `hz` times a second; a
    periodic one runs its filter twice so the end meets the start."""
    src = [rnd.uniform(-1, 1) for _ in range(n)]
    a, y1, y2, out = one_pole(hz), 0.0, 0.0, [0.0] * n
    for _ in range(2 if periodic else 1):
        for i in range(n):
            y1 += (src[i] - y1) * a
            y2 += (y1 - y2) * a
            out[i] = y2
    peak = max(1e-9, max(abs(v) for v in out))
    return [v / peak for v in out]


class Svf:
    """Topology-preserving state variable filter; safe to sweep every sample."""

    def __init__(self):
        self.s1 = self.s2 = 0.0

    def run(self, x, hz, q):
        g = math.tan(math.pi * min(hz, RATE * 0.45) / RATE)
        k = 1.0 / q
        h = 1.0 / (1.0 + g * (g + k))
        hp = (x - (g + k) * self.s1 - self.s2) * h
        bp = g * hp + self.s1
        self.s1 = g * hp + bp
        lp = g * bp + self.s2
        self.s2 = g * bp + lp
        return lp, bp, hp


def crackles(rnd, out, count, start=0, end=None, gain=1.0, wrap=True):
    """Fire crackle: short pops of bright noise, a few milliseconds each."""
    n = len(out)
    end = n if end is None else end
    for _ in range(count):
        at = rnd.randint(start, end - 1)
        length = int(RATE * rnd.uniform(0.002, 0.009))
        amp = gain * rnd.uniform(0.2, 1.0) ** 2
        prev = 0.0
        for i in range(length):
            x = rnd.uniform(-1, 1)
            pop = (x - prev) * amp * math.exp(-i / (length * 0.3))	# differenced: bright, not a thud
            prev = x
            j = at + i
            if j >= n:
                if not wrap:
                    break
                j -= n
            out[j] += pop


def fire_ignite(path):
    """A flame lighting: a low whoomph as the gas catches, then crackle."""
    rnd = random.Random(21)
    n = int(RATE * 1.0)
    out, f, lp2 = [0.0] * n, Svf(), 0.0
    flick = smooth_noise(rnd, n, 14, periodic=False)
    phase = 0.0
    for i in range(n):
        t = i / RATE
        catch = min(1.0, t / 0.05)
        env = catch * math.exp(-t * 3.2)
        cutoff = 250 + 2600 * min(1.0, t / 0.09) * math.exp(-t * 4.0)
        lp, _, _ = f.run(rnd.uniform(-1, 1), cutoff, 0.9)
        lp2 += (lp - lp2) * 0.35
        phase += 2 * math.pi * (38 + 30 * math.exp(-t * 9)) / RATE
        thump = math.sin(phase) * catch * math.exp(-t * 5.5)
        out[i] = lp2 * 2.2 * env * (0.75 + 0.25 * flick[i]) + thump * 0.9
    crackles(rnd, out, 26, int(RATE * 0.12), n - RATE // 20, 0.5, wrap=False)
    write_wav(path, out)


def fire_charge(path, period=1.2, spacing=0.5, bands=8, low=110.0, repeats=4):
    """A flame building up without end: a Shepard-Risset glissando made of
    flame roar instead of tones. Resonant bands of noise climb `spacing`
    octaves every `period` seconds, each fading in at the bottom and out at
    the top, so the roar seems to rise forever. The file is a seamless loop
    of `repeats` periods, each with its own noise; the casting stage plays
    it straight through its laps."""
    rnd = random.Random(31)
    n = int(round(RATE * period * repeats))
    step = n // repeats
    grain = step * bands		# one band's climb from bottom to top
    out = [0.0] * n
    for r in range(repeats):
        f1, f2 = Svf(), Svf()
        flick = 0.0
        for i in range(grain):
            x = i / grain
            hz = low * 2 ** (x * bands * spacing)
            env = math.sin(math.pi * x) ** 2
            # the flame's flutter quickens as the band climbs
            a = one_pole(5 + 14 * x)
            flick += (rnd.uniform(-1, 1) - flick) * a
            flutter = max(0.15, 1.0 + 0.55 * flick / (0.577 * math.sqrt(a / 2)))
            _, bp, _ = f1.run(rnd.uniform(-1, 1), hz, 12.0)	# narrow enough to hear the climb
            _, bp, _ = f2.run(bp, hz, 3.0)
            # white noise in a band of constant Q gets louder with pitch;
            # tilt it down so the top stays warm rather than glassy
            tilt = (low / hz) ** 0.65
            j = (r * step + i) % n
            out[j] += bp * env * tilt * flutter
    # The body under it: low, fluttering roar with no pitch, and crackle.
    body, f, lp2 = [0.0] * n, Svf(), 0.0
    wob = smooth_noise(rnd, n, 9)
    src = [rnd.uniform(-1, 1) for _ in range(n)]
    for p in range(2):
        for i in range(n):
            lp, _, _ = f.run(src[i], 420, 0.8)
            lp2 += (lp - lp2) * 0.3
            body[i] = lp2 * (0.7 + 0.3 * wob[i])
    pk_bands = max(abs(v) for v in out)
    pk_body = max(abs(v) for v in body)
    mix = [out[i] / pk_bands * 0.75 + body[i] / pk_body * 0.45 for i in range(n)]
    crackles(rnd, mix, int(18 * repeats * period), gain=0.35)
    write_wav(path, mix)


def torch_wind(path, seconds=5.0):
    """A torch flame pushed through the air, as a seamless loop: a low roar
    that flaps and flutters, and a soft wind under it with slow gusts. The
    flying stage plays it straight through its laps."""
    rnd = random.Random(41)
    n = int(round(RATE * seconds))
    flap = smooth_noise(rnd, n, 16)		# the flame tearing in the wind
    surge = smooth_noise(rnd, n, 2.5)
    gust = smooth_noise(rnd, n, 0.7)
    src_roar = [rnd.uniform(-1, 1) for _ in range(n)]
    src_wind = [rnd.uniform(-1, 1) for _ in range(n)]
    roar_f, fwoom, wind_f, wind_f2 = Svf(), Svf(), Svf(), Svf()
    lp2 = 0.0
    roar, wind = [0.0] * n, [0.0] * n
    for p in range(2):
        for i in range(n):
            t = i / n
            g = 0.5 + 0.5 * (0.7 * gust[i] + 0.3 * math.sin(2 * math.pi * 2 * t))
            lp, _, _ = roar_f.run(src_roar[i], 520 + 260 * surge[i], 0.7)
            lp2 += (lp - lp2) * 0.4
            _, low, _ = fwoom.run(src_roar[i], 150 + 40 * surge[i], 1.3)
            roar[i] = (lp2 + low * 0.8) * (0.62 + 0.38 * math.tanh(2.2 * flap[i])) * (0.85 + 0.15 * surge[i])
            _, bp, _ = wind_f.run(src_wind[i], 550 + 950 * g, 1.6)
            _, hp_bp, _ = wind_f2.run(bp, 700 + 1200 * g, 0.9)
            wind[i] = hp_bp * (0.35 + 0.65 * g)
    pr = max(abs(v) for v in roar)
    pw = max(abs(v) for v in wind)
    # the wind stays well under the flame: about 16 dB down
    mix = [roar[i] / pr + wind[i] / pw * 0.15 for i in range(n)]
    crackles(rnd, mix, int(10 * seconds), gain=0.3)
    write_wav(path, mix)


def fire_explosion(path, seconds=1.5):
    """A fireball bursting, dry: the shock front hits first and hardest, a
    wall of low noise whose brightness slams shut in tens of milliseconds,
    with a crack on top and a short burst of fire that dies quickly instead
    of ringing on. Everything is noise, nothing pitched, so the hit has no
    tone to bounce."""
    rnd = random.Random(51)
    n = int(RATE * seconds)
    out = [0.0] * n
    sub_a, sub_b, whump_f, blast_f, fire_f = Svf(), Svf(), Svf(), Svf(), Svf()
    for i in range(n):
        t = i / RATE
        front = min(1.0, t / 0.002)
        # the pressure wave: steeply low-passed noise, full for the first
        # 40 ms, then falling away fast
        lo, _, _ = sub_a.run(rnd.uniform(-1, 1), 160, 0.6)
        lo, _, _ = sub_b.run(lo, 160, 0.6)
        sub = lo * front * math.exp(-max(0.0, t - 0.04) * 11)
        # the whump: broadband at the front, closing down to the low end
        wl, _, _ = whump_f.run(rnd.uniform(-1, 1), 140 + 5200 * math.exp(-t * 35), 0.7)
        whump = wl * front * math.exp(-t * 9)
        # the crack riding on the front
        _, bp, _ = blast_f.run(rnd.uniform(-1, 1), 2600, 0.7)
        crack = bp * front * math.exp(-t * 70)
        # the fire bursting out, darkening and gone within the second
        fl, _, _ = fire_f.run(rnd.uniform(-1, 1), 220 + 2800 * math.exp(-t * 6), 0.8)
        fire = fl * min(1.0, t / 0.01) * math.exp(-t * 5.0)
        out[i] = sub * 11.0 + whump * 1.6 + crack * 0.6 + fire * 0.6
    crackles(rnd, out, 18, int(RATE * 0.08), int(RATE * 0.7), 0.2, wrap=False)
    # drive the front so it hits hard; the quiet tail stays as it is
    out = [math.tanh(2.4 * v) for v in out]
    fade = int(RATE * 0.12)
    for i in range(fade):
        out[n - 1 - i] *= i / fade
    write_wav(path, out)


# ---------------------------------------------------------------------------
# Effects
# ---------------------------------------------------------------------------
def keys(*k):
    """(t, v[, interp]) tuples -> curve JSON."""
    out = []
    for kk in k:
        out.append([kk[0], list(kk[1]) if isinstance(kk[1], (tuple, list)) else kk[1],
                    kk[2] if len(kk) > 2 else "linear"])
    v = out[0][1]
    return {"value": v, "keys": out}


class EffectBuilder:
    def __init__(self, name, duration, loop=True, background=(0.07, 0.075, 0.09), glow=0.0):
        self.e = {"format": "fxforge.effect", "version": 1, "name": name, "duration": duration, "loop": loop,
                  "background": list(background)}
        if glow > 0:
            self.e["glow"] = {"strength": glow, "threshold": 0.8, "radius": 0.5}
        self.e["tracks"] = []

    def track(self, kind, name, start, end, data, blend="additive", fade=(0, 0), weight=1.0, tint=(1, 1, 1, 1),
              position=(0, 0, 0), rotation=(0, 0, 0), scale=(1, 1, 1)):
        tid = len(self.e["tracks"]) + 1
        self.e["tracks"].append({
            "id": tid, "name": name, "type": kind, "enabled": True, "solo": False,
            "start": start, "end": end, "fadeIn": fade[0], "fadeOut": fade[1],
            "weight": weight, "tint": list(tint) if isinstance(tint, tuple) else tint, "blend": blend,
            "transform": {"position": list(position) if isinstance(position, tuple) else position,
                          "rotation": list(rotation) if isinstance(rotation, tuple) else rotation,
                          "scale": list(scale) if isinstance(scale, tuple) else scale},
            "data": data,
        })

        return tid

    def parameter(self, name, links, value=1.0, lo=0.0, hi=1.0, color=None):
        """An input a game sets: a number, or with `color` a colour. `links` are
        (track id, property[, at min, at max[, mode]])."""
        p = {"name": name, "type": "number", "value": value, "min": lo, "max": hi}
        if color:
            p = {"name": name, "type": "color", "color": list(color)}
        p["links"] = []
        for track, prop, *how in links:
            link = {"track": track, "property": prop, "mode": "replace" if color else (how[2] if len(how) > 2 else "multiply")}
            if not color:
                link["from"], link["to"] = how[0], how[1]
            p["links"].append(link)
        self.e.setdefault("parameters", []).append(p)

    def stage(self, name, start, loop=False, crossfade=0.0):
        """A named part of the timeline; a looping one repeats until the player moves on,
        its last `crossfade` seconds overlapping the next lap's first."""
        st = {"name": name, "start": start, "loop": loop}
        if crossfade > 0:
            st["crossfade"] = crossfade
        self.e.setdefault("stages", []).append(st)

    def save(self, path):
        self.e["nextId"] = len(self.e["tracks"]) + 1
        with open(path, "w") as f:
            json.dump(self.e, f, indent=2)
            f.write("\n")


def emitter(**kw):
    e = {"rate": 40, "shape": "cone", "radius": 0.2, "coneAngle": 25, "lifeMin": 0.8, "lifeMax": 1.6,
         "speedMin": 1.5, "speedMax": 3, "gravity": [0, -2, 0], "drag": 0.4, "texture": "dot", "seed": 1}
    e.update(kw)
    return e


def effects(dirpath):
    fire = keys((0, (1, 0.95, 0.7, 1)), (0.25, (1, 0.55, 0.12, 0.9)), (0.7, (0.7, 0.12, 0.03, 0.5)),
                (1, (0.2, 0.02, 0.0, 0)))
    smoke_col = keys((0, (0.25, 0.24, 0.26, 0)), (0.2, (0.3, 0.3, 0.32, 0.45)), (1, (0.12, 0.12, 0.13, 0)))
    arc_col = keys((0, (0.7, 0.95, 1, 1)), (0.5, (0.3, 0.55, 1, 0.8)), (1, (0.4, 0.1, 1, 0)))
    grow = keys((0, 0.05, "smooth"), (0.15, 0.25, "smooth"), (1, 0.0))

    # 1. Arcane burst: frosted glass crystals rise, a shockwave and sparks, smoke, sound and events.
    # The crystals shrink away rather than fade: vsd draws glass only at full
    # alpha, so a fade would hand them to the classic renderer mid-effect.
    e = EffectBuilder("Arcane burst", 3.0, glow=3.0)
    e.track("mesh", "crystals", 0.0, 3.0,
            {"model": "../models/crystal.glb", "clipA": "spin", "clipB": "pulse", "clipBlend": 0.35,
             "speed": 1.0, "loop": True, "emissive": 1.6, "glass": 0.7, "frost": 0.35},
            blend="alpha", fade=(0, 0),
            position=keys((0, (0, -1.2, 0), "smooth"), (0.6, (0, 0, 0), "smooth")),
            scale=keys((0, (0.3, 0.3, 0.3), "smooth"), (0.6, (1, 1, 1)), (2.4, (1, 1, 1), "smooth"),
                       (3.0, (0, 0, 0))))
    e.track("mesh", "shockwave", 0.45, 1.1, {"model": "../models/shockwave.glb", "clipA": "expand", "loop": False,
                                             "emissive": 2.0, "unlit": True},
            blend="additive", fade=(0, 0.35), tint=(0.6, 0.8, 1.0, 1.0), position=(0, 0.05, 0))
    e.track("particles", "sparks", 0.45, 2.4,
            {"emitter": emitter(rate=30, rateScale=keys((0, 1), (0.6, 0.2)), burstCount=140, burstTime=0.0,
                                shape="sphere", radius=0.15, speedMin=2.5, speedMax=5.5, lifeMin=0.5, lifeMax=1.2,
                                gravity=[0, -3.5, 0], drag=1.2, sizeOverLife=keys((0, 0.09), (1, 0.0)),
                                colorOverLife=arc_col, stretch=0.06, texture="spark", seed=7)},
            fade=(0, 0.4), position=(0, 0.6, 0))
    e.track("particles", "motes", 0.0, 3.0,
            {"emitter": emitter(rate=24, shape="ring", radius=0.9, coneAngle=70, speedMin=0.2, speedMax=0.6,
                                lifeMin=1.2, lifeMax=2.0, gravity=[0, 0.6, 0], drag=0.3, turbulence=1.5,
                                sizeOverLife=grow, colorOverLife=arc_col, texture="star", seed=3)},
            fade=(0.3, 0.6))
    e.track("particles", "smoke", 0.4, 3.0,
            {"emitter": emitter(rate=14, burstCount=12, shape="sphere", radius=0.3, speedMin=0.3, speedMax=0.9,
                                lifeMin=1.5, lifeMax=2.4, gravity=[0, 0.4, 0], drag=0.8, turbulence=0.6,
                                sizeOverLife=keys((0, 0.25, "smooth"), (1, 0.9)), colorOverLife=smoke_col,
                                spinMin=-30, spinMax=30, texture="smoke", seed=5)},
            blend="alpha", fade=(0.2, 0.8))
    e.track("sound", "impact", 0.45, 1.5, {"file": "../sounds/impact.wav", "volume": 0.9})
    e.track("sound", "sparkle", 0.0, 1.5, {"file": "../sounds/sparkle.wav", "volume": 0.5})
    e.track("events", "gameplay", 0.0, 3.0, {"events": [
        {"time": 0.0, "name": "start", "payload": ""},
        {"time": 0.45, "name": "impact", "payload": "damage=40;radius=2.5"},
        {"time": 2.4, "name": "fade", "payload": ""}]})
    # Decals on the ground: a sigil that opens under the crystals, and the
    # mark the burst leaves.
    e.track("decal", "sigil (decal)", 0.0, 3.0, {"texture": "ring", "size": [3.0, 1.0, 3.0]},
            fade=(0.3, 0.7), tint=(0.3, 0.6, 1.0, 0.9),
            scale=keys((0, (0.3, 1, 0.3), "smooth"), (0.6, (1, 1, 1))))
    e.track("decal", "scorch (decal)", 0.45, 3.0, {"texture": "scorch", "size": [3.4, 1.0, 3.4]},
            blend="alpha", fade=(0.05, 0.8), tint=(0.02, 0.01, 0.05, 0.95))
    e.save(os.path.join(dirpath, "arcane_burst.fxeffect"))

    # 2. Tentacle summon: a skinned mesh blending two clips, dust ring, whoosh.
    e = EffectBuilder("Tentacle summon", 4.0, background=(0.06, 0.05, 0.08))
    for i, (x, z, rot) in enumerate([(0, 0, 0), (0.7, 0.3, 40), (-0.6, 0.45, -50)]):
        e.track("mesh", "tentacle %d" % (i + 1), 0.15 * i, 4.0,
                {"model": "../models/tentacle.glb", "clipA": "wave", "clipB": "curl",
                 "clipBlend": keys((0, 0, "smooth"), (1.2, 1, "smooth"), (2.4, 0)),
                 "speed": 1.0 + 0.15 * i, "clipOffset": 0.3 * i, "emissive": 0.6},
                blend="alpha", fade=(0.1, 0.6),
                position=keys((0, (x, -2.0, z), "smooth"), (0.8, (x, 0, z))),
                rotation=(0, rot, 0), scale=(0.8 - 0.15 * i,) * 3)
    e.track("particles", "dust ring", 0.0, 1.6,
            {"emitter": emitter(rate=0, burstCount=90, shape="ring", radius=0.5, coneAngle=12, speedMin=1.2,
                                speedMax=2.4, lifeMin=0.8, lifeMax=1.5, gravity=[0, -0.4, 0], drag=1.6,
                                sizeOverLife=keys((0, 0.15, "smooth"), (1, 0.55)), colorOverLife=smoke_col,
                                texture="smoke", seed=21)},
            blend="alpha", fade=(0, 0.5))
    e.track("particles", "embers", 0.3, 4.0,
            {"emitter": emitter(rate=35, shape="sphere", radius=0.6, speedMin=0.3, speedMax=1.0,
                                gravity=[0, 1.2, 0], turbulence=2.0, lifeMin=0.8, lifeMax=1.4,
                                sizeOverLife=keys((0, 0.05), (1, 0.0)),
                                colorOverLife=keys((0, (0.9, 0.4, 1, 1)), (1, (0.3, 0.1, 0.8, 0))),
                                texture="dot", seed=9)},
            fade=(0.5, 0.5))
    e.track("sound", "whoosh", 0.0, 1.5, {"file": "../sounds/whoosh.wav", "volume": 1.0})
    e.track("events", "gameplay", 0.0, 4.0, {"events": [
        {"time": 0.0, "name": "start", "payload": ""},
        {"time": 0.8, "name": "grab", "payload": "stun=1.5"}]})
    # Decals: a pool of ooze that climbs the foot of each tentacle (a skinned
    # mesh), and the summoning circle on top of it.
    e.track("decal", "pool (decal)", 0.0, 4.0, {"texture": "scorch", "size": [3.6, 0.7, 3.6], "maxSlope": 90},
            blend="alpha", fade=(0.5, 0.6), tint=(0.14, 0.02, 0.22, 1.0))
    e.track("decal", "circle (decal)", 0.0, 4.0, {"texture": "ring", "size": [3.2, 1.0, 3.2], "meshes": False},
            fade=(0.2, 0.8), tint=(0.65, 0.2, 1.0, 0.9),
            scale=keys((0, (0.2, 1, 0.2), "smooth"), (0.8, (1, 1, 1))))
    e.save(os.path.join(dirpath, "tentacle_summon.fxeffect"))

    # 3. Fire fountain: dynamic flames next to their prebaked twin.
    e = EffectBuilder("Fire fountain", 2.5, glow=2.0)
    flame = emitter(rate=70, shape="cone", radius=0.12, coneAngle=14, speedMin=1.8, speedMax=3.0,
                    lifeMin=0.6, lifeMax=1.1, gravity=[0, 1.0, 0], drag=0.9, turbulence=2.5,
                    sizeOverLife=keys((0, 0.18, "smooth"), (0.3, 0.3, "smooth"), (1, 0.05)), sizeRandom=0.3,
                    colorOverLife=fire, texture="smoke", seed=11)
    e.track("particles", "flames (dynamic)", 0.0, 2.5, {"emitter": flame}, fade=(0.1, 0.3), position=(-0.8, 0, 0))
    e.track("baked", "flames (baked)", 0.0, 2.5,
            {"cache": "fire_fountain_flames.fxbake", "fps": 30, "texture": "smoke", "stretch": 0,
             "loopCache": False, "source": flame, "sourceTransform": {"position": [0.8, 0, 0]}},
            fade=(0.1, 0.3))
    e.track("particles", "sparks", 0.0, 2.5,
            {"emitter": emitter(rate=25, shape="cone", radius=0.1, coneAngle=30, speedMin=3, speedMax=5,
                                lifeMin=0.4, lifeMax=0.9, gravity=[0, -6, 0], drag=0.3,
                                sizeOverLife=keys((0, 0.04), (1, 0.0)),
                                colorOverLife=keys((0, (1, 0.9, 0.5, 1)), (1, (1, 0.3, 0.05, 0))),
                                stretch=0.05, texture="spark", seed=4)},
            position=(-0.8, 0, 0))
    e.track("sound", "crackle", 0.0, 2.5, {"file": "../sounds/whoosh.wav", "volume": 0.6, "pitch": 0.6, "loop": True})
    e.track("events", "gameplay", 0.0, 2.5, {"events": [{"time": 0.0, "name": "ignite", "payload": ""}]})
    e.save(os.path.join(dirpath, "fire_fountain.fxeffect"))


    # 4. Gravity well: the emitter shapes, looks, forces and colliders together.
    e = EffectBuilder("Gravity well", 6.0)
    centre = (0, 0.7, 0)
    e.track("mesh", "orb", 0.0, 6.0, {"model": "../models/orb.glb", "loop": True, "emissive": 0.4},
            blend="alpha", fade=(0.3, 0.3), position=centre, scale=(0.9, 0.9, 0.9))
    # Models as particles: they rain from a box, bounce off the orb and settle on the floor.
    e.track("particles", "shards (mesh)", 0.0, 6.0,
            {"emitter": emitter(rate=keys((0, 26), (3.5, 26), (4.2, 0)), shape="box", boxSize=[1.3, 0.1, 1.3],
                                direction="random", speedMin=0.2, speedMax=0.9, lifeMin=2.2, lifeMax=3.0,
                                gravity=[0, -7, 0], drag=0.1, spinMin=-240, spinMax=240,
                                spinOverLife=keys((0, 1), (1, 0.15)),
                                sizeOverLife=keys((0, 0.0), (0.06, 0.16), (0.85, 0.16), (1, 0.0)), sizeRandom=0.4,
                                colorOverLife=keys((0, (1, 0.9, 0.7, 1)), (1, (1, 0.45, 0.2, 1))),
                                mesh="../models/shard.glb", shading="lit", emissive=0.25,
                                forceScale=0, collide=True, collisionRadius=0.06, seed=21)},
            blend="alpha", position=(0, 3.0, 0))
    # Sprites along their velocity: a torus of dust that the vortex and the attractor wind into the orb.
    e.track("particles", "dust (velocity)", 0.0, 6.0,
            {"emitter": emitter(rate=160, shape="torus", radius=keys((0, 1.5, "smooth"), (3, 2.0, "smooth"), (6, 1.5)),
                                tubeRadius=0.12, direction="random", speedMin=0.1, speedMax=0.4,
                                lifeMin=2.0, lifeMax=3.2, gravity=[0, 0, 0], drag=0.5,
                                sizeOverLife=keys((0, 0.0), (0.15, 0.07), (1, 0.03)),
                                colorOverLife=keys((0, (0.5, 0.8, 1, 0)), (0.15, (0.5, 0.8, 1, 1)), (1, (0.8, 0.5, 1, 0.6))),
                                orient="velocity", stretch=0.35, texture="spark", collide=False, seed=5)},
            fade=(0.2, 0.4), position=centre)
    # An atlas of puffs, lit, dissolving by erosion; the wind carries it.
    e.track("particles", "steam (atlas)", 0.0, 6.0,
            {"emitter": emitter(rate=keys((0, 14), (2, 30), (4, 14)), shape="line", length=2.0, direction="up",
                                speedMin=0.4, speedMax=0.9, lifeMin=1.8, lifeMax=2.6, gravity=[0, 0.5, 0], drag=0.6,
                                turbulence=0.8, spinMin=-25, spinMax=25,
                                sizeOverLife=keys((0, 0.25, "smooth"), (1, 0.95)), sizeRandom=0.3,
                                colorOverLife=keys((0, (0.8, 0.85, 0.95, 0)), (0.15, (0.8, 0.85, 0.95, 0.55)),
                                                   (1, (0.6, 0.65, 0.8, 0.35))),
                                texture="puffs", tilesX=4, tilesY=4, flipMode="life", shading="lit",
                                erosionOverLife=keys((0, 0), (0.5, 0.1), (1, 1)), softEdge=0.25,
                                collide=False, seed=31)},
            blend="alpha", fade=(0.3, 0.5), position=(0, 0.05, -3.0))
    # Flat on the ground: a ring every 0.8 s, drawn with screen blending.
    e.track("particles", "ripples (horizontal)", 0.0, 6.0,
            {"emitter": emitter(rate=0, burstCount=1, burstTime=0.0, burstInterval=0.8, shape="point",
                                speedMin=0, speedMax=0, lifeMin=1.6, lifeMax=1.6, gravity=[0, 0, 0], drag=0,
                                sizeOverLife=keys((0, 0.6, "smooth"), (1, 4.6)),
                                colorOverLife=keys((0, (0.35, 0.7, 1, 0.9)), (1, (0.5, 0.3, 1, 0))),
                                orient="horizontal", texture="ring", forceScale=0, collide=False, seed=2)},
            blend="screen", position=(0, 0.02, 0))
    # Upright cards with hard edges: cutout blending, eaten away by erosion.
    e.track("particles", "blades (vertical)", 0.0, 6.0,
            {"emitter": emitter(rate=9, shape="ring", radius=2.3, arc=keys((0, 90), (2.5, 360)), direction="up",
                                speedMin=0.15, speedMax=0.4, lifeMin=1.6, lifeMax=2.2, gravity=[0, 0, 0], drag=0,
                                sizeOverLife=keys((0, 0.0, "smooth"), (0.2, 0.5, "smooth"), (1, 0.6)),
                                colorOverLife=keys((0, (0.3, 1, 0.8, 1)), (1, (0.2, 0.5, 1, 1))),
                                orient="vertical", texture="shard", emissive=0.5,
                                erosionOverLife=keys((0, 0), (0.6, 0), (1, 1)), softEdge=0.02,
                                forceScale=0, collide=False, seed=13)},
            blend="cutout", position=(0, 0.3, 0))
    # Bubbles with a rim: brightest at their silhouette.
    e.track("particles", "bubbles (rim)", 0.0, 6.0,
            {"emitter": emitter(rate=10, shape="hemisphere", radius=1.2, emitFromSurface=True, direction="outward",
                                speedMin=0.1, speedMax=0.3, lifeMin=2.0, lifeMax=3.0, gravity=[0, 0.35, 0], drag=0.4,
                                sizeOverLife=keys((0, 0.0, "smooth"), (0.2, 0.14, "smooth"), (0.95, 0.18), (1, 0.0)),
                                sizeRandom=0.5, colorOverLife=keys((0, (0.45, 0.85, 1, 0.8)), (1, (0.8, 0.55, 1, 0.8))),
                                texture="dot", shading="rim", emissive=0.0, forceScale=0.15, seed=17)},
            blend="alpha", position=(0, 0.1, 0))
    e.track("force", "vortex", 0.0, 6.0, {"kind": "vortex", "strength": 5.0, "radius": 3.2, "falloff": "linear"},
            fade=(0.4, 0.4), position=centre)
    e.track("force", "attractor", 0.0, 6.0,
            {"kind": "attractor", "strength": keys((0, 2.0, "smooth"), (3, 4.5, "smooth"), (6, 2.0)), "radius": 3.2,
             "falloff": "linear", "absorbRadius": 0.5},
            position=centre)
    e.track("force", "wind", 0.0, 6.0,
            {"kind": "wind", "strength": keys((0, 0.0, "smooth"), (2, 3.0, "smooth"), (4, 0.5, "smooth"), (6, 0.0)),
             "radius": 1.3, "falloff": "constant"},
            position=(0, 1.0, -3.3))
    e.track("collider", "floor", 0.0, 6.0, {"shape": "plane", "bounce": 0.35, "friction": 0.45})
    e.track("collider", "orb", 0.0, 6.0, {"shape": "sphere", "radius": 0.45, "bounce": 0.55, "friction": 0.1},
            position=centre)
    e.track("events", "gameplay", 0.0, 6.0, {"events": [{"time": 0.0, "name": "open", "payload": ""},
                                                        {"time": 4.2, "name": "close", "payload": ""}]})
    # A lit decal playing an atlas: mist churning on the floor under the orb.
    e.track("decal", "mist (atlas decal)", 0.0, 6.0,
            {"texture": "billow", "size": [3.8, 1.0, 3.8], "tilesX": 4, "tilesY": 4, "lit": True,
             "frame": keys((0, 0), (6, 7.9))},
            blend="alpha", fade=(0.6, 0.6), tint=(0.35, 0.5, 0.9, 0.55))
    e.save(os.path.join(dirpath, "gravity_well.fxeffect"))

    # 5. Fireball: one effect in stages. The cast gathers, then holds (looping)
    # until the game lets it go; it flies (looping) until it hits something.
    # In the editor, N or "Next stage" moves on. Rates are level across each
    # looping stage, and each lap crossfades into the next, so a lap joins
    # up; smoke tracks come before the fire tracks so the fire draws over
    # them.
    D = 5.2
    e = EffectBuilder("Fireball", D, loop=False, background=(0.045, 0.04, 0.045), glow=3.0)
    e.stage("cast start", 0.0)
    e.stage("casting", 0.6, loop=True, crossfade=0.3)
    e.stage("cast out", 1.6)
    e.stage("flying", 2.0, loop=True, crossfade=0.2)
    e.stage("hit", 2.6)
    hand, fly = (-1.3, 1.1, 0.0), (1.4, 0.8, 0.0)
    orb_path = keys((0, hand), (1.6, hand, "smooth"), (2.0, fly))
    floor_path = keys((0, (hand[0], 0.01, 0)), (1.6, (hand[0], 0.01, 0), "smooth"), (2.0, (fly[0], 0.01, 0)))
    ground = (fly[0], 0.01, 0.0)
    grow = keys((0, 0.0, "smooth"), (0.6, 1.0))
    # Fire burns white, then yellow, orange and a deep red as it cools; the
    # colours go past 1 so the hottest parts clip to white.
    fire = keys((0, (3.0, 2.4, 1.6, 0)), (0.08, (3.0, 2.2, 1.3, 1)), (0.3, (2.4, 1.1, 0.35, 0.9)),
                (0.6, (1.3, 0.38, 0.07, 0.6)), (1, (0.3, 0.04, 0.0, 0)))
    blast = keys((0, (6.0, 4.5, 3.4, 0)), (0.06, (6.0, 4.2, 2.8, 0.85)), (0.16, (2.4, 1.3, 0.45, 0.9)), (0.35, (1.4, 0.45, 0.1, 0.8)),
                 (0.6, (0.7, 0.16, 0.04, 0.65)), (0.8, (0.18, 0.08, 0.05, 0.45)), (1, (0.1, 0.08, 0.07, 0)))
    core = keys((0, (3.0, 2.6, 1.8, 0.8)), (0.2, (2.4, 1.4, 0.5, 0.6)), (0.6, (1.2, 0.35, 0.06, 0.3)),
                (1, (0.3, 0.05, 0.0, 0)))
    trail_fire = keys((0, (3.0, 2.2, 1.3, 0)), (0.06, (3.0, 2.0, 1.1, 0.7)), (0.25, (2.2, 0.9, 0.25, 0.6)),
                      (0.6, (1.1, 0.3, 0.05, 0.4)), (1, (0.3, 0.04, 0.0, 0)))
    sparks_col = keys((0, (3.0, 2.4, 1.5, 1)), (0.3, (2.6, 1.1, 0.3, 1)), (1, (1.0, 0.2, 0.03, 0)))
    embers_col = keys((0, (1.8, 0.9, 0.3, 0)), (0.2, (2.0, 0.8, 0.2, 1)), (1, (1.0, 0.2, 0.02, 0)))
    # Smoke starts lit by the fire, goes sooty, then thins to grey.
    smoke = keys((0, (1.1, 0.55, 0.25, 0)), (0.06, (0.8, 0.4, 0.2, 0.9)), (0.22, (0.24, 0.19, 0.17, 0.9)),
                 (0.6, (0.2, 0.19, 0.19, 0.6)), (1, (0.25, 0.24, 0.24, 0)))
    thin_smoke = keys((0, (0.9, 0.45, 0.2, 0)), (0.1, (0.45, 0.3, 0.22, 0.5)), (0.4, (0.2, 0.18, 0.17, 0.4)),
                      (1, (0.22, 0.21, 0.2, 0)))
    dust = keys((0, (0.5, 0.4, 0.32, 0)), (0.1, (0.42, 0.35, 0.3, 0.55)), (1, (0.33, 0.3, 0.28, 0)))
    still = dict(forceScale=0, collide=False)
    flames = dict(texture="flames", tilesX=4, tilesY=4)
    billow = dict(texture="billow", tilesX=4, tilesY=4, flipMode="life")
    flat = dict(orient="horizontal", spinMin=0, spinMax=0, sizeRandom=0)

    # --- on the hand, cast start and casting ---------------------------------
    # Light thrown on the floor under the orb, wherever it is.
    e.track("particles", "floor light", 0.0, 2.6,
            {"emitter": emitter(rate=30, shape="point", speedMin=0, speedMax=0, lifeMin=0.3, lifeMax=0.3,
                                gravity=[0, 0, 0], drag=0, worldSpace=False, sizeOverLife=keys((0, 3.2)),
                                colorOverLife=keys((0, (1.2, 0.45, 0.12, 0)), (0.5, (1.2, 0.45, 0.12, 0.1)),
                                                   (1, (1.2, 0.45, 0.12, 0))),
                                texture="glow", seed=31, **flat, **still)},
            weight=grow, position=floor_path)
    # Thin smoke curling up off the held orb.
    e.track("particles", "held smoke", 0.3, 2.0,
            {"emitter": emitter(rate=keys((0, 4), (0.3, 16), (1.3, 16), (1.32, 0)), shape="sphere", radius=0.15,
                                direction="up", speedMin=0.4, speedMax=0.7, lifeMin=1.0, lifeMax=1.4,
                                gravity=[0, 0.8, 0], drag=0.6, turbulence=1.0, spinMin=-30, spinMax=30,
                                sizeOverLife=keys((0, 0.2, "smooth"), (1, 0.75)), sizeRandom=0.3,
                                colorOverLife=thin_smoke, erosionOverLife=keys((0, 0), (0.6, 0.2), (1, 1)),
                                softEdge=0.3, seed=33, **billow, **still)},
            blend="alpha", position=(hand[0], hand[1] + 0.25, 0))
    # Embers and wisps of fire pulled in from all round, wound by a vortex.
    e.track("force", "swirl", 0.0, 1.6, {"kind": "vortex", "strength": 3.5, "radius": 1.6, "falloff": "linear"},
            position=hand, rotation=(90, 0, 0))
    e.track("particles", "gathering wisps", 0.0, 1.9,
            {"emitter": emitter(rate=keys((0, 30), (0.6, 45), (1.6, 45), (1.62, 0)), shape="sphere", radius=1.2,
                                direction="inward", speedMin=1.2, speedMax=1.7, lifeMin=0.6, lifeMax=0.75,
                                gravity=[0, 0, 0], drag=0, orient="velocity", stretch=1.4,
                                sizeOverLife=keys((0, 0.03, "smooth"), (0.5, 0.13, "smooth"), (1, 0.05)),
                                colorOverLife=keys((0, (1.2, 0.4, 0.08, 0)), (0.5, (1.6, 0.6, 0.15, 0.5)),
                                                   (1, (2.4, 1.3, 0.5, 0))),
                                flipMode="loop", flipFps=18, collide=False, seed=35, **flames)},
            fade=(0, 0.3), position=hand)
    e.track("particles", "gathering embers", 0.0, 1.9,
            {"emitter": emitter(rate=keys((0, 60), (0.6, 110), (1.6, 110), (1.62, 0)), shape="sphere",
                                radius=1.4, direction="inward", speedMin=1.6, speedMax=2.4, lifeMin=0.5,
                                lifeMax=0.7, gravity=[0, 0, 0], drag=0,
                                sizeOverLife=keys((0, 0.02), (0.7, 0.05), (1, 0.0)), colorOverLife=embers_col,
                                orient="velocity", stretch=0.08, texture="spark", collide=False, seed=37)},
            fade=(0, 0.3), position=hand)
    # The orb: a white-hot core, churning fire round it, a halo, flames
    # licking off it and sparks spitting. All ride on the orb's path.
    e.track("mesh", "orb core", 0.0, 2.6, {"model": "../models/orb.glb", "loop": True, "emissive": 1.6, "unlit": True},
            blend="additive", tint=(1.0, 0.75, 0.45, 1.0), position=orb_path,
            scale=keys((0, (0.01, 0.01, 0.01), "smooth"), (0.6, (0.16, 0.16, 0.16), "smooth"),
                       (1.1, (0.18, 0.18, 0.18), "smooth"), (1.6, (0.16, 0.16, 0.16), "smooth"),
                       (2.0, (0.14, 0.14, 0.14), "smooth"), (2.3, (0.16, 0.16, 0.16), "smooth"),
                       (2.6, (0.14, 0.14, 0.14))))
    e.track("particles", "orb fire", 0.0, 2.6,
            {"emitter": emitter(rate=40, shape="sphere", radius=0.05, speedMin=0, speedMax=0, lifeMin=0.25,
                                lifeMax=0.4, gravity=[0, 0, 0], drag=0, worldSpace=False, spinMin=-60, spinMax=60,
                                sizeOverLife=keys((0, 0.42, "smooth"), (0.5, 0.58, "smooth"), (1, 0.5)),
                                sizeRandom=0.2,
                                colorOverLife=keys((0, (2.0, 1.1, 0.4, 0)), (0.3, (1.8, 0.8, 0.22, 0.55)),
                                                   (1, (1.2, 0.35, 0.06, 0))),
                                flipMode="loop", flipFps=20, seed=39, **flames, **still)},
            weight=grow, position=orb_path)
    e.track("particles", "orb halo", 0.0, 2.6,
            {"emitter": emitter(rate=40, shape="point", speedMin=0, speedMax=0, lifeMin=0.25, lifeMax=0.3,
                                gravity=[0, 0, 0], drag=0, worldSpace=False, spinMin=0, spinMax=0,
                                sizeOverLife=keys((0, 1.6, "smooth"), (0.5, 1.9, "smooth"), (1, 1.7)),
                                sizeRandom=0.1,
                                colorOverLife=keys((0, (1.0, 0.4, 0.1, 0)), (0.5, (1.0, 0.4, 0.1, 0.12)),
                                                   (1, (1.0, 0.45, 0.12, 0))),
                                texture="glow", seed=41, **still)},
            weight=grow, position=orb_path)
    e.track("particles", "orb licks", 0.3, 2.6,
            {"emitter": emitter(rate=keys((0, 15), (0.3, 40), (2.3, 40)), shape="sphere", radius=0.16,
                                emitFromSurface=True, direction="outward", speedMin=0.3, speedMax=0.7,
                                lifeMin=0.3, lifeMax=0.5, gravity=[0, 2.5, 0], drag=0.8, turbulence=2.0,
                                spinMin=-90, spinMax=90, sizeOverLife=keys((0, 0.24, "smooth"), (1, 0.06)),
                                sizeRandom=0.3, colorOverLife=fire, flipMode="loop", flipFps=20, seed=43,
                                **flames, **still)},
            position=orb_path)
    e.track("particles", "orb crackle", 0.6, 1.6,
            {"emitter": emitter(rate=22, shape="sphere", radius=0.15, direction="outward", speedMin=1.5,
                                speedMax=3.2, lifeMin=0.3, lifeMax=0.6, gravity=[0, -4, 0], drag=0.5,
                                sizeOverLife=keys((0, 0.04), (1, 0.0)), colorOverLife=sparks_col,
                                orient="velocity", stretch=0.05, texture="spark", seed=45, **still)},
            position=hand)

    # --- cast out ------------------------------------------------------------
    throw = dict(position=hand, rotation=(0, 0, -90))		# cones point along +X
    e.track("particles", "release smoke", 1.6, 3.4,
            {"emitter": emitter(rate=0, burstCount=16, burstTime=0.04, shape="cone", radius=0.15, coneAngle=35,
                                speedMin=0.5, speedMax=1.6, lifeMin=1.0, lifeMax=1.6, gravity=[0, 0.6, 0],
                                drag=2.0, turbulence=0.6, spinMin=-30, spinMax=30,
                                sizeOverLife=keys((0, 0.3, "smooth"), (1, 1.1)), sizeRandom=0.3,
                                colorOverLife=thin_smoke, erosionOverLife=keys((0, 0), (0.5, 0.15), (1, 1)),
                                softEdge=0.3, seed=51, **billow, **still)},
            blend="alpha", **throw)
    e.track("particles", "release flash", 1.6, 1.9,
            {"emitter": emitter(rate=0, burstCount=1, burstTime=0.0, shape="point", speedMin=0, speedMax=0,
                                lifeMin=0.25, lifeMax=0.25, gravity=[0, 0, 0], drag=0, sizeRandom=0,
                                sizeOverLife=keys((0, 1.0, "smooth"), (0.3, 3.0, "smooth"), (1, 3.4)),
                                colorOverLife=keys((0, (3.0, 2.0, 1.0, 0.8)), (1, (1.0, 0.3, 0.05, 0))),
                                texture="glow", seed=53, **still)},
            position=hand)
    e.track("particles", "release blast", 1.6, 2.3,
            {"emitter": emitter(rate=0, burstCount=40, burstTime=0.0, shape="cone", radius=0.12, coneAngle=25,
                                speedMin=3.0, speedMax=7.0, lifeMin=0.3, lifeMax=0.55, gravity=[0, 1.0, 0],
                                drag=4.0, spinMin=-90, spinMax=90,
                                sizeOverLife=keys((0, 0.25, "smooth"), (0.4, 0.55, "smooth"), (1, 0.6)),
                                sizeRandom=0.3, colorOverLife=fire, flipMode="life", seed=55, **flames, **still)},
            **throw)
    e.track("particles", "release sparks", 1.6, 2.4,
            {"emitter": emitter(rate=0, burstCount=90, burstTime=0.0, shape="cone", radius=0.1, coneAngle=22,
                                speedMin=4, speedMax=8.5, lifeMin=0.25, lifeMax=0.55, gravity=[0, -2, 0], drag=1.6,
                                sizeOverLife=keys((0, 0.06), (1, 0.0)), colorOverLife=sparks_col,
                                orient="velocity", stretch=0.06, texture="spark", seed=57, **still)},
            **throw)

    # --- flying --------------------------------------------------------------
    # The orb holds still in the effect and its trail streams back, so a game
    # moves the effect along the path. Trails stop emitting when the flight
    # ends and their particles play out.
    trail_at = dict(position=fly, rotation=(0, 0, 90))		# cones point along -X
    stop = lambda r: keys((0, r), (0.6, r), (0.62, 0))
    e.track("particles", "trail smoke", 2.0, 3.6,
            {"emitter": emitter(rate=stop(60), shape="cone", radius=0.15, coneAngle=12, speedMin=3.0, speedMax=4.0,
                                lifeMin=0.8, lifeMax=1.3, gravity=[0, 0.6, 0], drag=1.8, turbulence=1.0,
                                spinMin=-40, spinMax=40, sizeOverLife=keys((0, 0.25, "smooth"), (1, 1.0)),
                                sizeRandom=0.3, colorOverLife=thin_smoke,
                                erosionOverLife=keys((0, 0), (0.6, 0.15), (1, 1)), softEdge=0.3, seed=61,
                                **billow, **still)},
            blend="alpha", fade=(0.05, 0.4), **trail_at)
    e.track("particles", "trail glow", 2.0, 2.9,
            {"emitter": emitter(rate=stop(40), shape="cone", radius=0.1, coneAngle=6, speedMin=4.0, speedMax=5.0,
                                lifeMin=0.3, lifeMax=0.35, gravity=[0, 0, 0], drag=1.5, spinMin=0, spinMax=0,
                                sizeOverLife=keys((0, 1.2), (1, 0.9)), sizeRandom=0.1,
                                colorOverLife=keys((0, (1.0, 0.4, 0.1, 0.16)), (1, (0.8, 0.15, 0.02, 0))),
                                texture="glow", seed=63, **still)},
            fade=(0.05, 0.3), **trail_at)
    e.track("particles", "trail fire", 2.0, 2.9,
            {"emitter": emitter(rate=stop(200), shape="cone", radius=0.15, coneAngle=8, speedMin=5.0, speedMax=7.0,
                                lifeMin=0.35, lifeMax=0.6, gravity=[0, 1.0, 0], drag=2.0, turbulence=2.0,
                                spinMin=-120, spinMax=120,
                                sizeOverLife=keys((0, 0.42, "smooth"), (0.3, 0.55, "smooth"), (1, 0.25)),
                                sizeRandom=0.3, colorOverLife=trail_fire, flipMode="loop", flipFps=24, seed=65,
                                **flames, **still)},
            fade=(0.05, 0.3), **trail_at)
    e.track("particles", "trail sparks", 2.0, 2.9,
            {"emitter": emitter(rate=stop(70), shape="cone", radius=0.12, coneAngle=30, speedMin=2.0, speedMax=5.0,
                                lifeMin=0.3, lifeMax=0.6, gravity=[0, -3, 0], drag=0.6,
                                sizeOverLife=keys((0, 0.05), (1, 0.0)), colorOverLife=sparks_col,
                                orient="velocity", stretch=0.05, texture="spark", seed=67, **still)},
            **trail_at)

    # --- hit -----------------------------------------------------------------
    # A white flash; a ball of fire that blooms, slows and rises into rolling
    # smoke; burning debris and sparks bouncing on the floor; a shock ring
    # and dust thrown along the ground; the ground left glowing; embers.
    hit_end = D
    e.track("particles", "dust ring", 2.6, hit_end,
            {"emitter": emitter(rate=0, burstCount=50, burstTime=0.04, shape="ring", radius=0.5, coneAngle=80,
                                speedMin=3.0, speedMax=5.0, lifeMin=1.0, lifeMax=1.6, gravity=[0, 0.3, 0],
                                drag=3.0, turbulence=0.5, spinMin=-30, spinMax=30,
                                sizeOverLife=keys((0, 0.3, "smooth"), (1, 1.2)), sizeRandom=0.3,
                                colorOverLife=dust, erosionOverLife=keys((0, 0), (0.5, 0.15), (1, 1)),
                                softEdge=0.3, seed=71, **billow, **still)},
            blend="alpha", position=(fly[0], 0.08, 0))
    e.track("particles", "explosion smoke", 2.6, hit_end,
            {"emitter": emitter(rate=keys((0, 0), (0.1, 30), (0.5, 0)), burstCount=45, burstTime=0.1,
                                shape="sphere", radius=0.5, direction="outward", speedMin=0.8, speedMax=2.2,
                                lifeMin=2.0, lifeMax=2.6, gravity=[0, 1.4, 0], drag=1.6, turbulence=0.7,
                                spinMin=-20, spinMax=20, sizeOverLife=keys((0, 0.7, "smooth"), (1, 2.6)),
                                sizeRandom=0.3, colorOverLife=smoke, erosionOverLife=keys((0, 0), (0.6, 0.15), (1, 1)),
                                softEdge=0.3, seed=73, **billow, **still)},
            blend="alpha", position=fly)
    e.track("particles", "smoke column", 2.6, hit_end,
            {"emitter": emitter(rate=keys((0, 0), (0.25, 22), (1.0, 22), (1.3, 0)), shape="sphere", radius=0.3,
                                direction="up", speedMin=1.0, speedMax=1.6, lifeMin=1.4, lifeMax=1.8,
                                gravity=[0, 0.8, 0], drag=0.8, turbulence=0.8, spinMin=-20, spinMax=20,
                                sizeOverLife=keys((0, 0.5, "smooth"), (1, 1.6)), sizeRandom=0.3,
                                colorOverLife=smoke, erosionOverLife=keys((0, 0), (0.6, 0.15), (1, 1)),
                                softEdge=0.3, seed=75, **billow, **still)},
            blend="alpha", position=(fly[0], fly[1] - 0.3, 0))
    e.track("particles", "floor glow", 2.6, hit_end,
            {"emitter": emitter(rate=0, burstCount=1, burstTime=0.0, shape="point", speedMin=0, speedMax=0,
                                lifeMin=1.8, lifeMax=1.8, gravity=[0, 0, 0], drag=0,
                                sizeOverLife=keys((0, 3.0, "smooth"), (0.08, 6.5, "smooth"), (1, 5.0)),
                                colorOverLife=keys((0, (2.0, 0.9, 0.3, 0.9)), (0.15, (1.6, 0.5, 0.1, 0.6)),
                                                   (1, (0.4, 0.08, 0.0, 0))),
                                texture="glow", seed=77, **flat, **still)},
            position=ground)
    e.track("particles", "ground embers", 2.6, hit_end,
            {"emitter": emitter(rate=0, burstCount=1, burstTime=0.05, shape="point", speedMin=0, speedMax=0,
                                lifeMin=2.5, lifeMax=2.5, gravity=[0, 0, 0], drag=0,
                                sizeOverLife=keys((0, 2.4, "smooth"), (0.1, 3.0)),
                                colorOverLife=keys((0, (2.4, 0.9, 0.2, 0)), (0.04, (2.4, 0.9, 0.2, 1)),
                                                   (0.4, (1.6, 0.35, 0.05, 0.8)), (1, (0.6, 0.08, 0.0, 0))),
                                texture="scorch", seed=79, **flat, **still)},
            position=ground)
    e.track("particles", "ground shock", 2.6, 3.3,
            {"emitter": emitter(rate=0, burstCount=1, burstTime=0.02, shape="point", speedMin=0, speedMax=0,
                                lifeMin=0.5, lifeMax=0.5, gravity=[0, 0, 0], drag=0,
                                sizeOverLife=keys((0, 0.5, "smooth"), (1, 5.5)),
                                colorOverLife=keys((0, (2.0, 1.0, 0.4, 0.9)), (1, (0.6, 0.2, 0.05, 0))),
                                texture="ring", seed=81, **flat, **still)},
            position=(fly[0], 0.03, 0))
    e.track("particles", "impact flash", 2.6, 3.1,
            {"emitter": emitter(rate=0, burstCount=1, burstTime=0.0, shape="point", speedMin=0, speedMax=0,
                                lifeMin=0.35, lifeMax=0.35, gravity=[0, 0, 0], drag=0, sizeRandom=0,
                                sizeOverLife=keys((0, 2.0, "smooth"), (0.2, 4.5, "smooth"), (1, 5.0)),
                                colorOverLife=keys((0, (3.0, 2.6, 2.0, 0.8)), (0.3, (2.0, 0.9, 0.3, 0.35)),
                                                   (1, (0.6, 0.15, 0.0, 0))),
                                texture="glow", seed=83, **still)},
            position=fly)
    e.track("particles", "fireball", 2.6, 4.4,
            {"emitter": emitter(rate=0, burstCount=70, burstTime=0.0, shape="sphere", radius=0.25,
                                direction="outward", speedMin=2.5, speedMax=5.5, lifeMin=0.8, lifeMax=1.4,
                                gravity=[0, 1.5, 0], drag=3.5, turbulence=1.0, spinMin=-40, spinMax=40,
                                sizeOverLife=keys((0, 0.5, "smooth"), (0.25, 1.3, "smooth"), (1, 1.6)),
                                sizeRandom=0.35, colorOverLife=blast, flipMode="life",
                                erosionOverLife=keys((0, 0), (0.5, 0.1), (1, 0.8)), softEdge=0.3, seed=85,
                                **flames, **still)},
            blend="alpha", position=fly)
    e.track("particles", "fireball core", 2.6, 4.0,
            {"emitter": emitter(rate=0, burstCount=24, burstTime=0.08, shape="sphere", radius=0.2,
                                direction="outward", speedMin=1.5, speedMax=3.0, lifeMin=0.6, lifeMax=1.0,
                                gravity=[0, 1.8, 0], drag=3.0, turbulence=1.0, spinMin=-60, spinMax=60,
                                sizeOverLife=keys((0, 0.4, "smooth"), (0.3, 0.9, "smooth"), (1, 1.0)),
                                sizeRandom=0.3, colorOverLife=core, flipMode="life", seed=87, **flames, **still)},
            position=fly)
    e.track("particles", "burning debris", 2.6, 4.4,
            {"emitter": emitter(rate=0, burstCount=16, burstTime=0.0, shape="hemisphere", radius=0.2,
                                direction="outward", speedMin=3.0, speedMax=6.0, lifeMin=0.9, lifeMax=1.4,
                                gravity=[0, -7, 0], drag=0.3, spinMin=-180, spinMax=180,
                                sizeOverLife=keys((0, 0.25), (1, 0.08)), sizeRandom=0.3, colorOverLife=fire,
                                flipMode="loop", flipFps=20, forceScale=0, collide=True, collisionRadius=0.05,
                                seed=89, **flames)},
            position=fly)
    e.track("particles", "debris sparks", 2.6, hit_end,
            {"emitter": emitter(rate=0, burstCount=140, burstTime=0.0, shape="sphere", radius=0.15,
                                direction="outward", speedMin=4.0, speedMax=10.0, lifeMin=0.7, lifeMax=1.5,
                                gravity=[0, -9, 0], drag=0.5, sizeOverLife=keys((0, 0.07), (1, 0.0)),
                                colorOverLife=sparks_col, orient="velocity", stretch=0.06, texture="spark",
                                forceScale=0, collide=True, collisionRadius=0.02, seed=91)},
            position=fly)
    e.track("particles", "ground fire", 2.6, 4.6,
            {"emitter": emitter(rate=keys((0, 0), (0.15, 60), (1.0, 40), (1.6, 0)), shape="ring", radius=0.7,
                                coneAngle=90, direction="up", speedMin=0.4, speedMax=0.9, lifeMin=0.3, lifeMax=0.6,
                                gravity=[0, 1.5, 0], drag=0.5, turbulence=1.5, spinMin=-60, spinMax=60,
                                sizeOverLife=keys((0, 0.28, "smooth"), (1, 0.08)), sizeRandom=0.4,
                                colorOverLife=fire, flipMode="loop", flipFps=20, seed=93, **flames, **still)},
            position=(fly[0], 0.05, 0))
    e.track("particles", "drifting embers", 2.7, hit_end,
            {"emitter": emitter(rate=keys((0, 90), (1.0, 30), (1.6, 0)), shape="sphere", radius=0.8, speedMin=0.2,
                                speedMax=0.8, lifeMin=1.2, lifeMax=2.2, gravity=[0, 0.9, 0], drag=0.4,
                                turbulence=2.5, sizeOverLife=keys((0, 0.045), (1, 0.0)), colorOverLife=embers_col,
                                texture="spark", seed=95, **still)},
            position=fly)

    e.track("collider", "floor", 0.0, D, {"shape": "plane", "bounce": 0.35, "friction": 0.3})
    e.track("sound", "ignite", 0.0, 1.0, {"file": "../sounds/fire_ignite.wav", "volume": 0.4})
    # Rises without end while the cast is held; it carries a short tail into the release.
    e.track("sound", "flame build-up", 0.15, 1.75, {"file": "../sounds/fire_charge.wav", "loop": True,
                                                   "volume": keys((0, 0.15, "smooth"), (0.45, 0.42))},
            fade=(0.3, 0.15))
    # Sounds end before the flying loop, or each lap would play them again.
    e.track("sound", "release", 1.6, 2.0, {"file": "../sounds/whoosh.wav", "volume": 0.5, "pitch": 2.2},
            fade=(0.0, 0.12))
    # Starts before the flying stage, so its fade-in is over when the laps begin.
    e.track("sound", "torch in the wind", 1.85, 2.6, {"file": "../sounds/torch_wind.wav", "volume": 0.45, "loop": True},
            fade=(0.15, 0.0))
    e.track("sound", "explosion", 2.6, D, {"file": "../sounds/fire_explosion.wav", "volume": 1.0})
    e.track("events", "gameplay", 0.0, D, {"events": [
        {"time": 0.0, "name": "cast_begin", "payload": ""},
        {"time": 1.6, "name": "launch", "payload": "speed=12"},
        {"time": 2.6, "name": "impact", "payload": "damage=60;radius=2.0"}]})
    e.save(os.path.join(dirpath, "fireball.fxeffect"))

    # 6. Rockfall: dynamic particles. They push each other, so they heap up on
    # the block and spill down its sides instead of passing through one another.
    # They fall glowing and cool as they lie, so the fresh ones stand out.
    # Cutout blending writes depth, which lets stones that touch cut into each
    # other cleanly.
    D = 7.0
    e = EffectBuilder("Rockfall", D, background=(0.06, 0.06, 0.07))
    falling = keys((0, 1), (4.0, 1), (4.5, 0))
    e.track("mesh", "block", 0.0, D, {"model": "../models/plinth.glb", "emissive": 0.0},
            blend="alpha", scale=(1.3, 0.7, 1.3))
    e.track("particles", "rocks (dynamic)", 0.0, D,
            {"emitter": emitter(rate=150, rateScale=falling, maxParticles=1500, shape="cone",
                                radius=0.36, coneAngle=5, speedMin=2.2, speedMax=2.8,
                                lifeMin=8, lifeMax=8, gravity=[0, -9.8, 0], drag=0.0, spinMin=-260, spinMax=260,
                                spinOverLife=keys((0, 1), (0.1, 0.6), (0.16, 0)),
                                sizeOverLife=keys((0, 0.17)), sizeRandom=0.35,
                                colorOverLife=keys((0, (0.95, 0.5, 0.15, 1)), (0.09, (0.85, 0.27, 0.06, 1)),
                                                   (0.2, (0.48, 0.1, 0.035, 1)), (0.34, (0.2, 0.1, 0.08, 1)),
                                                   (0.6, (0.17, 0.155, 0.15, 1))),
                                mesh="../models/rock.glb", shading="lit", emissive=0.3, collide=True,
                                simulation="dynamic",
                                physics={"radius": 0.065, "friction": 0.9, "bounce": 0.05,
                                         "substeps": 3, "iterations": 4},
                                seed=8)},
            blend="cutout", position=(0, 3.0, 0), rotation=(180, 0, 0))
    e.track("particles", "trail", 0.0, D,
            {"emitter": emitter(rate=22, rateScale=falling, shape="cone", radius=0.3, coneAngle=8,
                                speedMin=1.5, speedMax=3.5, lifeMin=0.7, lifeMax=1.3, gravity=[0, -3.0, 0], drag=1.0,
                                turbulence=1.2, spinMin=-40, spinMax=40, sizeOverLife=keys((0, 0.45, "smooth"), (1, 1.1)),
                                colorOverLife=keys((0, (0.4, 0.2, 0.1, 0)), (0.3, (0.34, 0.2, 0.14, 0.14)),
                                                   (1, (0.16, 0.14, 0.14, 0))),
                                texture="puffs", flipMode="life", softEdge=0.7, shading="lit", collide=False, seed=6)},
            blend="alpha", position=(0, 3.0, 0), rotation=(180, 0, 0))
    e.track("particles", "sparks", 0.6, D,
            {"emitter": emitter(rate=130, rateScale=falling, shape="hemisphere", radius=0.3, speedMin=1.5, speedMax=5.0,
                                lifeMin=0.3, lifeMax=0.9, gravity=[0, -7, 0], drag=0.5,
                                sizeOverLife=keys((0, 0.05), (1, 0.012)),
                                colorOverLife=keys((0, (1, 0.8, 0.4, 1)), (0.5, (1, 0.4, 0.1, 1)), (1, (0.7, 0.1, 0.02, 0))),
                                orient="velocity", stretch=0.05, texture="spark", collide=True, seed=5)},
            position=(0, 0.85, 0))
    e.track("particles", "dust", 0.65, D,
            {"emitter": emitter(rate=46, rateScale=falling, shape="ring", radius=0.75, coneAngle=12, speedMin=0.4,
                                speedMax=1.3, lifeMin=1.2, lifeMax=2.4, gravity=[0, 0.15, 0], drag=1.4, turbulence=0.5,
                                spinMin=-25, spinMax=25, sizeOverLife=keys((0, 0.4, "smooth"), (0.3, 1.0, "smooth"), (1, 1.9)),
                                colorOverLife=keys((0, (0.4, 0.3, 0.24, 0)), (0.15, (0.42, 0.35, 0.3, 0.26)),
                                                   (1, (0.3, 0.28, 0.27, 0))),
                                texture="puffs", flipMode="life", softEdge=0.7, shading="lit", collide=False, seed=3)},
            blend="alpha", fade=(0.1, 1.0), position=(0, 0.1, 0))
    # the light the hot heap throws: on the floor round the block, and in the air
    heat = keys((0, (1.0, 0.36, 0.1, 0)), (0.12, (1.0, 0.36, 0.1, 0.1)), (0.3, (1.0, 0.36, 0.1, 0.4)),
                (0.6, (1.0, 0.34, 0.09, 0.65)), (0.72, (1.0, 0.28, 0.07, 0.5)), (1, (0.9, 0.18, 0.03, 0.05)))
    for name, orient, size, at in (("floor glow", "horizontal", 6.0, (0, 0.02, 0)), ("halo", "camera", 3.6, (0, 1.0, 0))):
        e.track("particles", name, 0.0, D,
                {"emitter": emitter(rate=0, burstCount=1, maxParticles=1, shape="point", speedMin=0, speedMax=0,
                                    lifeMin=D, lifeMax=D, gravity=[0, 0, 0], drag=0.0, spinMin=0, spinMax=0,
                                    sizeOverLife=keys((0, size)), sizeRandom=0.0,
                                    colorOverLife=heat, orient=orient, texture="glow", collide=False, forceScale=0.0, seed=2)},
                blend="screen", position=at)
    e.track("collider", "floor", 0.0, D, {"shape": "plane", "bounce": 0.1, "friction": 0.9})
    e.track("collider", "block collider", 0.0, D,
            {"shape": "box", "size": [1.3, 0.7, 1.3], "bounce": 0.08, "friction": 0.9}, position=(0, 0.35, 0))
    e.save(os.path.join(dirpath, "rockfall.fxeffect"))

    # 7. Water pour: fluid particles from a spout, held by the inside of a box
    # that a glass tank shows. They keep their volume, so the tank fills up
    # and the surface levels out. Surface tension (cohesion) holds the stream
    # together, and the water is pale while it falls and deep once it lies still.
    # It is drawn as one surface; its low alpha lets the boulder show through.
    D = 7.0
    e = EffectBuilder("Water pour", D)
    pour = keys((0, 0), (0.25, 1), (5.0, 1), (5.3, 0))
    e.track("mesh", "tank frame", 0.0, D, {"model": "../models/tank.glb", "loop": True}, blend="alpha",
            position=(0, 0.05, 0))
    e.track("mesh", "spout pipe", 0.0, D, {"model": "../models/spout.glb", "loop": True}, blend="alpha",
            position=(-0.62, 1.76, 0))
    e.track("mesh", "boulder", 0.0, D, {"model": "../models/rock.glb", "loop": True}, blend="alpha",
            tint=(0.3, 0.29, 0.28, 1.0), position=(0.41, 0.3, 0), rotation=(0, 40, 0), scale=(0.72, 0.72, 0.72))
    e.track("particles", "water (fluid)", 0.0, D,
            {"emitter": emitter(rate=keys((0, 800)), rateScale=pour, maxParticles=4096, shape="cone",
                                radius=0.1, coneAngle=2, speedMin=3.0, speedMax=3.2, lifeMin=9, lifeMax=9,
                                gravity=[0, -9.8, 0], drag=0.0, spinMin=0, spinMax=0,
                                sizeOverLife=keys((0, 0.14)), sizeRandom=0.2,
                                colorOverLife=keys((0, (0.42, 0.74, 0.82, 0.3)), (0.045, (0.6, 0.86, 0.92, 0.4)),
                                                   (0.1, (0.12, 0.53, 0.68, 0.34)), (0.25, (0.025, 0.35, 0.54, 0.31)),
                                                   (0.6, (0.011, 0.25, 0.45, 0.3))),
                                texture="dot", orient="velocity", stretch=0.06, shading="lit", emissive=0.28,
                                collide=True, simulation="fluid",
                                physics={"radius": 0.03, "viscosity": 0.08, "cohesion": 0.4, "substeps": 2, "iterations": 4,
                                         "surface": True, "smoothing": 0.7},
                                seed=4)},
            blend="alpha", position=(-0.72, 1.8, 0), rotation=(0, 0, -112))
    e.track("particles", "spray", 0.45, 5.6,
            {"emitter": emitter(rate=keys((0, 170)), rateScale=keys((0, 0), (0.2, 1), (4.5, 1), (4.8, 0)),
                                maxParticles=300, shape="cone", radius=0.16, coneAngle=55, speedMin=1.0, speedMax=2.8,
                                lifeMin=0.35, lifeMax=0.7, gravity=[0, -9.8, 0], drag=0.3, spinMin=0, spinMax=0,
                                sizeOverLife=keys((0, 0.034), (1, 0.018)), sizeRandom=0.5,
                                colorOverLife=keys((0, (0.8, 0.95, 1.0, 0.9)), (0.7, (0.6, 0.85, 1.0, 0.7)),
                                                   (1, (0.5, 0.8, 1.0, 0.0))),
                                texture="dot", orient="velocity", stretch=0.03, collide=True, seed=9)},
            blend="alpha", position=(0.5, 0.6, 0))
    e.track("particles", "mist", 0.5, 6.0,
            {"emitter": emitter(rate=keys((0, 9)), rateScale=keys((0, 0), (0.3, 1), (4.4, 1), (4.8, 0)),
                                maxParticles=40, shape="sphere", radius=0.22, speedMin=0.05, speedMax=0.25,
                                lifeMin=0.8, lifeMax=1.4, gravity=[0, 0.12, 0], drag=0.8, spinMin=-20, spinMax=20,
                                sizeOverLife=keys((0, 0.25), (1, 0.7)), sizeRandom=0.3,
                                colorOverLife=keys((0, (0.7, 0.88, 1.0, 0.0)), (0.25, (0.7, 0.88, 1.0, 0.22)),
                                                   (1, (0.7, 0.88, 1.0, 0.0))),
                                texture="glow", seed=12)},
            blend="screen", position=(0.5, 0.6, 0))
    e.track("mesh", "tank panes", 0.0, D, {"model": "../models/tank_glass.glb", "loop": True, "glass": 0.92},
            blend="alpha", position=(0, 0.05, 0))
    e.track("collider", "tank walls", 0.0, D,
            {"shape": "box", "size": [1.6, 4.0, 0.9], "inside": True, "bounce": 0.0, "friction": 0.05},
            position=(0, 2.05, 0))
    e.track("collider", "boulder collider", 0.0, D, {"shape": "sphere", "radius": 0.3, "bounce": 0.0, "friction": 0.05},
            position=(0.41, 0.3, 0))
    e.save(os.path.join(dirpath, "water_pour.fxeffect"))

    # 8. Flame: a fluid that falls upwards. Its gravity is the lift of hot gas
    # and its drag the air around it; surface tension draws it out into
    # tongues, which the orb pushes aside as it swings through. As much is
    # emitted as fits through the mouth, or it would burst there. Screen
    # blending lets sheets pile up from red through orange to yellow without
    # clipping to a flat white.
    e = EffectBuilder("Flame", D, background=(0.03, 0.026, 0.03), glow=3.0)
    mouth = (0, 0.27, 0)
    # The orb swings through the fire and back, across the default view; a
    # shell of light on it turns to face the fire, and a little to the viewer.
    across = math.radians(35)

    def swing(y, w, *times):
        at = lambda x: (round(x * math.cos(across), 4), y, round(-x * math.sin(across), 4))
        return (keys(*((t, at(w if k % 2 else -w), "smooth") for t, k in zip(times, (0, 0, 1, 2, 2)))),
                keys(*((t, (0, 65, -65) if k % 2 else (0, 5, 65), "smooth") for t, k in zip(times, (0, 0, 1, 2, 2)))))
    orb_at, facing = swing(1.3, 1.1, 0, 0.5, 2.6, 4.7, D)
    burning = keys((0, 0, "smooth"), (0.45, 1, "smooth"), (4.5, 1, "smooth"), (4.9, 0))
    churn = dict(tilesX=4, tilesY=4)
    halo = dict(shape="point", speedMin=0, speedMax=0, lifeMin=0.2, lifeMax=0.3, gravity=[0, 0, 0], drag=0,
                spinMin=0, spinMax=0, sizeRandom=0.12, texture="glow", collide=False)
    flicker = lambda r, g, b, a: keys((0, (r, g, b, 0)), (0.5, (r, g, b, a)), (1, (r, g, b, 0)))
    e.track("mesh", "brazier", 0.0, D, {"model": "../models/brazier.glb"}, blend="alpha")
    e.track("mesh", "coals", 0.0, D, {"model": "../models/coals.glb", "emissive": 1.4}, blend="alpha")
    e.track("mesh", "orb", 0.0, D, {"model": "../models/orb.glb", "emissive": 0.0}, blend="alpha",
            tint=(0.9, 0.62, 0.36, 1.0), position=orb_at, scale=(0.64, 0.64, 0.64))
    e.track("mesh", "orb heat", 0.0, D, {"model": "../models/orb_heat.glb", "emissive": 0.0, "unlit": True},
            weight=burning, position=orb_at, rotation=facing,
            scale=(0.64, 0.64, 0.64))
    e.track("particles", "floor light", 0.0, D,
            {"emitter": emitter(rate=30, rateScale=burning, sizeOverLife=keys((0, 4.2)),
                                colorOverLife=flicker(1.2, 0.42, 0.1, 0.13), orient="horizontal", seed=7, **halo)},
            position=(0, 0.01, 0))
    e.track("particles", "smoke", 0.5, D,
            {"emitter": emitter(rate=26, rateScale=burning, shape="sphere", radius=0.16, direction="up", speedMin=0.9,
                                speedMax=1.3, lifeMin=1.0, lifeMax=1.5, gravity=[0, 1.2, 0], drag=0.8, turbulence=1.6,
                                spinMin=-40, spinMax=40, sizeOverLife=keys((0, 0.35, "smooth"), (1, 1.15)), sizeRandom=0.3,
                                colorOverLife=keys((0, (0.3, 0.14, 0.07, 0)), (0.45, (0.16, 0.11, 0.09, 0.2)),
                                                   (0.65, (0.12, 0.11, 0.11, 0.18)), (1, (0.1, 0.1, 0.11, 0))),
                                erosionOverLife=keys((0, 0), (0.4, 0.15), (1, 0.9)), softEdge=0.4,
                                texture="billow", flipMode="life", collide=False, seed=5, **churn)},
            blend="alpha", position=(0, 1.6, 0))
    e.track("particles", "halo", 0.0, D,
            {"emitter": emitter(rate=30, rateScale=burning, sizeOverLife=keys((0, 3.4)),
                                colorOverLife=flicker(1.1, 0.36, 0.08, 0.10), seed=8, **halo)},
            position=(0, 0.95, 0))
    e.track("particles", "flame (fluid)", 0.0, D,
            {"emitter": emitter(rate=620, rateScale=burning, maxParticles=2000, shape="cone", radius=0.25, coneAngle=4,
                                speedMin=0.9, speedMax=1.5, lifeMin=0.45, lifeMax=1.15, gravity=[0, 5.5, 0], drag=1.4,
                                turbulence=2.4, orient="velocity", stretch=0.32, rotationMin=0, rotationMax=0,
                                spinMin=0, spinMax=0,
                                sizeOverLife=keys((0, 0.1, "smooth"), (0.12, 0.28, "smooth"), (0.45, 0.5, "smooth"), (1, 0.3)), sizeRandom=0.4,
                                colorOverLife=keys((0, (1, 0.55, 0.2, 0)), (0.12, (1, 0.5, 0.15, 0.34)),
                                                   (0.4, (1, 0.36, 0.07, 0.34)), (0.7, (0.9, 0.2, 0.025, 0.34)),
                                                   (1, (0.5, 0.05, 0.0, 0))),
                                erosionOverLife=keys((0, 0), (0.35, 0.05), (1, 0.8)), softEdge=0.5,
                                texture="tongues", flipMode="loop", flipFps=22, collide=True, simulation="fluid",
                                physics={"radius": 0.04, "viscosity": 0.08, "cohesion": 0.25, "substeps": 2,
                                         "iterations": 3},
                                seed=21, **churn)},
            blend="screen", position=mouth)
    e.track("particles", "embers", 0.2, D,
            {"emitter": emitter(rate=48, rateScale=burning, shape="cone", radius=0.24, coneAngle=16, speedMin=1.0,
                                speedMax=2.6, lifeMin=0.8, lifeMax=1.7, gravity=[0, 1.6, 0], drag=0.6, turbulence=7,
                                sizeOverLife=keys((0, 0.05), (0.7, 0.035), (1, 0.0)),
                                colorOverLife=keys((0, (1.8, 0.95, 0.35, 1)), (0.4, (1.6, 0.55, 0.12, 1)),
                                                   (1, (1.2, 0.2, 0.03, 0))),
                                orient="velocity", stretch=0.5, texture="spark", seed=6)},
            position=(0, 0.35, 0))
    e.track("collider", "floor", 0.0, D, {"shape": "plane", "bounce": 0.3, "friction": 0.3})
    e.track("collider", "orb collider", 0.0, D, {"shape": "sphere", "radius": 0.33, "bounce": 0.0, "friction": 0.02},
            position=orb_at)
    e.track("sound", "burning", 0.0, 4.9, {"file": "../sounds/torch_wind.wav", "volume": 0.6, "pitch": 1.0, "loop": True},
            fade=(0.4, 0.6))
    e.save(os.path.join(dirpath, "flame.fxeffect"))

    # 9. Smoke: the same with less lift, more drag and no surface tension. It
    # keeps its volume, so it swells and rolls, and the orb leaves a wake in it.
    # The coals light it from below: it leaves them orange, turns sooty, then
    # pales. Its puffs carry no painted light, so all are lit from one side.
    D = 8.0
    e = EffectBuilder("Smoke", D, background=(0.05, 0.055, 0.07))
    orb_at, facing = swing(1.5, 1.35, 0, 1.0, 3.1, 5.6, D)
    smoking = keys((0, 0, "smooth"), (0.3, 1), (4.6, 1), (5.2, 0))
    e.track("mesh", "brazier", 0.0, D, {"model": "../models/brazier.glb"}, blend="alpha")
    e.track("mesh", "coals", 0.0, D, {"model": "../models/coals.glb", "emissive": 1.2}, blend="alpha")
    e.track("mesh", "orb", 0.0, D, {"model": "../models/orb.glb", "emissive": 0.0}, blend="alpha",
            tint=(0.9, 0.62, 0.36, 1.0), position=orb_at, scale=(0.8, 0.8, 0.8))
    e.track("particles", "floor light", 0.0, D,
            {"emitter": emitter(rate=30, rateScale=smoking, sizeOverLife=keys((0, 2.2)),
                                colorOverLife=flicker(1.2, 0.4, 0.1, 0.08), orient="horizontal", seed=7, **halo)},
            position=(0, 0.01, 0))
    e.track("particles", "smoke (fluid)", 0.0, D,
            {"emitter": emitter(rate=230, rateScale=smoking, maxParticles=2000, shape="cone", radius=0.24, coneAngle=4,
                                speedMin=1.0, speedMax=1.4, lifeMin=1.8, lifeMax=2.9, gravity=[0, 2.0, 0], drag=1.4,
                                turbulence=1.2, spinMin=-18, spinMax=18,
                                sizeOverLife=keys((0, 0.26, "smooth"), (0.25, 0.65, "smooth"), (1, 1.35)), sizeRandom=0.4,
                                colorOverLife=keys((0, (2.2, 0.8, 0.2, 0)), (0.05, (1.5, 0.5, 0.13, 0.7)),
                                                   (0.13, (0.36, 0.2, 0.14, 0.8)), (0.25, (0.2, 0.18, 0.18, 0.8)),
                                                   (0.6, (0.34, 0.34, 0.37, 0.6)), (1, (0.52, 0.53, 0.57, 0))),
                                erosionOverLife=keys((0, 0), (0.5, 0.05), (1, 0.6)), softEdge=0.7,
                                texture="puffs", flipMode="life", shading="lit", collide=True,
                                simulation="fluid",
                                physics={"radius": 0.06, "viscosity": 0.12, "substeps": 1, "iterations": 3},
                                seed=22, **churn)},
            blend="alpha", position=mouth)
    e.track("particles", "coal glow", 0.0, D,
            {"emitter": emitter(rate=30, rateScale=smoking, sizeOverLife=keys((0, 1.5)),
                                colorOverLife=flicker(1.2, 0.4, 0.09, 0.14), seed=8, **halo)},
            position=(0, 0.42, 0))
    e.track("particles", "embers", 0.2, D,
            {"emitter": emitter(rate=14, rateScale=smoking, shape="cone", radius=0.2, coneAngle=14, speedMin=0.9,
                                speedMax=1.8, lifeMin=0.8, lifeMax=1.8, gravity=[0, 1.2, 0], drag=0.7, turbulence=5,
                                sizeOverLife=keys((0, 0.045), (0.7, 0.03), (1, 0.0)),
                                colorOverLife=keys((0, (1.8, 0.85, 0.3, 1)), (1, (1.2, 0.2, 0.03, 0))),
                                orient="velocity", stretch=0.4, texture="spark", seed=6)},
            position=(0, 0.35, 0))
    e.track("collider", "floor", 0.0, D, {"shape": "plane", "bounce": 0.3, "friction": 0.3})
    e.track("collider", "orb collider", 0.0, D, {"shape": "sphere", "radius": 0.42, "bounce": 0.0, "friction": 0.02},
            position=orb_at)
    e.save(os.path.join(dirpath, "smoke.fxeffect"))


    # 10. Surface decals: what a decal's relief, surface and glow maps do. The
    # ground breaks open over something molten, shots chip a wall, a blast
    # leaves embers in its soot and a leak spreads into a puddle.
    D = 9.0
    e = EffectBuilder("Surface Decals", D, background=(0.045, 0.05, 0.062))
    maps = lambda name, *kinds: {"texture": "../textures/%s.png" % name,
                                 **{k + "Map": "../textures/%s_%s.png" % (name, k) for k in kinds}}
    out = 0.9   # how long the scene takes to clear at the end
    wall_z = -1.45
    top = 0.04  # of the floor
    e.track("mesh", "floor", 0.0, D, {"model": "../models/floor.glb"}, blend="alpha", position=(0, 0, 0.4))
    e.track("mesh", "wall", 0.0, D, {"model": "../models/wall.glb"}, blend="alpha", position=(0.15, top, wall_z))
    split = (-0.95, top, 0.5)
    alive = keys((0, 0), (0.5, 0.0), (1.4, 1), (7.4, 1), (8.0, 0))
    e.track("decal", "molten ground (decal)", 0.3, D,
            {**maps("molten", "relief", "surface", "glow"), "size": [3.2, 0.5, 3.2], "lit": True, "relief": 1.0,
             "depth": 0.12, "softEdge": 0.06,
             "erosion": keys((0, 1), (0.25, 0.86, "smooth"), (2.6, 0.0)),
             "glow": keys((0, 3.2), (0.5, 2.6, "smooth"), (2.2, 1.5, "smooth"), (3.2, 2.1, "smooth"),
                          (4.3, 1.4, "smooth"), (5.4, 2.0, "smooth"), (6.6, 1.3, "smooth"), (8.7, 0.1))},
            blend="alpha", fade=(0, out), position=split, rotation=(0, 20, 0))
    e.track("particles", "heat on the ground", 0.0, D,
            {"emitter": emitter(rate=30, rateScale=alive, shape="point", speedMin=0, speedMax=0, lifeMin=0.3, lifeMax=0.45,
                                gravity=[0, 0, 0], drag=0, spinMin=0, spinMax=0, sizeOverLife=3.0, sizeRandom=0.1,
                                colorOverLife=keys((0, (1.2, 0.4, 0.09, 0)), (0.5, (1.2, 0.4, 0.09, 0.055)),
                                                   (1, (1.2, 0.4, 0.09, 0))),
                                texture="glow", orient="horizontal", seed=31)},
            position=(split[0], top + 0.02, split[2]))
    e.track("particles", "embers", 0.5, D,
            {"emitter": emitter(rate=26, rateScale=alive, shape="cone", radius=0.8, coneAngle=10, speedMin=0.3,
                                speedMax=1.0, lifeMin=1.0, lifeMax=2.2, gravity=[0, 0.5, 0], drag=0.6, turbulence=3.5,
                                sizeOverLife=keys((0, 0.0), (0.1, 0.035), (0.7, 0.025), (1, 0.0)),
                                colorOverLife=keys((0, (1.9, 0.9, 0.3, 1)), (0.5, (1.6, 0.5, 0.1, 1)),
                                                   (1, (1.0, 0.18, 0.03, 0))),
                                orient="velocity", stretch=0.35, texture="spark", seed=32)},
            position=(split[0], top + 0.02, split[2]))

    # shots along the wall: x, height, size, the atlas tile
    shots = [(-1.45, 1.22, 0.40, 0), (-1.02, 1.42, 0.34, 3), (-0.62, 1.12, 0.42, 1), (-0.12, 1.36, 0.36, 2),
             (0.28, 1.05, 0.44, 0), (0.62, 1.44, 0.35, 1), (1.02, 1.18, 0.41, 3)]
    for k, (x, y, size, tile) in enumerate(shots):
        at = round(2.5 + 0.19 * k, 3)
        spot = (x + 0.15, y, wall_z)
        e.track("decal", "bullet hole %d (decal)" % (k + 1), at, D,
                {**maps("bullet_holes", "relief", "surface"), "size": [1.4 * size, 0.3, 1.4 * size], "tilesX": 2, "tilesY": 2,
                 "frame": tile, "lit": True, "relief": 1.0, "depth": 0.05, "maxSlope": 60},
                blend="alpha", fade=(0, out), position=spot, rotation=(-90, 180, 0) if k % 3 == 1 else (90, 0, 0))
    # One emitter each for all the shots: it steps along the wall between
    # them and its rate pulses at each. Bursts would go on after the last.
    step = lambda z: keys(*((max(round(0.19 * (k - 0.5), 3), 0), (x + 0.15, y, z), "step")
                            for k, (x, y, _, _) in enumerate(shots)))
    pulse = 0.02
    pulses = keys(*(key for k in range(len(shots))
                    for key in ((round(0.19 * k, 3), 1.0, "step"), (round(0.19 * k + pulse, 3), 0.0, "step"))))
    e.track("particles", "shot sparks", 2.5, 4.4,
            {"emitter": emitter(rate=13 / pulse, rateScale=pulses, shape="cone", radius=0.02, coneAngle=52, speedMin=1.6, speedMax=5.0,
                                lifeMin=0.15, lifeMax=0.45, gravity=[0, -6, 0], drag=1.5,
                                sizeOverLife=keys((0, 0.045), (1, 0.0)),
                                colorOverLife=keys((0, (2.2, 1.6, 0.8, 1)), (1, (1.5, 0.4, 0.06, 0))),
                                orient="velocity", stretch=0.6, texture="spark", seed=33)},
            position=step(wall_z + 0.03), rotation=(90, 0, 0))
    e.track("particles", "shot dust", 2.5, 5.6,
            {"emitter": emitter(rate=6 / pulse, rateScale=pulses, shape="cone", radius=0.04, coneAngle=30, speedMin=0.3, speedMax=1.3,
                                lifeMin=0.5, lifeMax=1.1, gravity=[0, -0.25, 0], drag=2.6, spinMin=-50, spinMax=50,
                                sizeOverLife=keys((0, 0.1), (1, 0.5)), sizeRandom=0.3,
                                colorOverLife=keys((0, (0.52, 0.51, 0.49, 0.5)), (1, (0.42, 0.41, 0.4, 0))),
                                erosionOverLife=keys((0, 0), (1, 0.8)), softEdge=0.5, shading="lit",
                                texture="puffs", tilesX=4, tilesY=4, flipMode="life", seed=34)},
            blend="alpha", position=step(wall_z + 0.03), rotation=(90, 0, 0))

    # the blast at the foot of the wall
    burst, boom = (1.0, top, -0.5), 4.55
    e.track("decal", "scorch (decal)", boom, D,
            {**maps("scorch", "relief", "surface", "glow"), "size": [2.1, 1.0, 2.1], "lit": True, "relief": 1.0,
             "depth": 0.02, "maxSlope": 80, "softEdge": 0.3, "erosion": keys((0, 0.5), (0.18, 0)),
             "glow": keys((0, 6.0), (0.5, 3.4, "smooth"), (3.4, 0.7, "smooth"), (4.4, 0.0))},
            blend="alpha", fade=(0, out), position=burst, rotation=(0, 35, 0))
    e.track("particles", "blast flash", boom, boom + 0.4,
            {"emitter": emitter(rate=0, burstCount=2, shape="point", speedMin=0, speedMax=0, lifeMin=0.16, lifeMax=0.22,
                                gravity=[0, 0, 0], drag=0, sizeOverLife=keys((0, 1.4), (1, 2.8)),
                                colorOverLife=keys((0, (2.0, 1.4, 0.8, 0.9)), (1, (1.2, 0.4, 0.1, 0))),
                                texture="glow", seed=35)}, position=(burst[0], top + 0.3, burst[2]))
    e.track("particles", "blast fire", boom, boom + 1.0,
            {"emitter": emitter(rate=0, burstCount=22, shape="hemisphere", radius=0.12, speedMin=0.8, speedMax=2.6,
                                lifeMin=0.3, lifeMax=0.7, gravity=[0, 1.2, 0], drag=3.0, spinMin=-90, spinMax=90,
                                sizeOverLife=keys((0, 0.3), (1, 0.9)), sizeRandom=0.4,
                                colorOverLife=keys((0, (1.9, 1.2, 0.5, 1)), (0.4, (1.4, 0.45, 0.09, 0.9)),
                                                   (1, (0.3, 0.05, 0.02, 0))),
                                erosionOverLife=keys((0, 0), (1, 0.85)), softEdge=0.35,
                                texture="billow", tilesX=4, tilesY=4, flipMode="life", seed=36)},
            blend="screen", position=(burst[0], top + 0.12, burst[2]))
    e.track("particles", "blast sparks", boom, boom + 1.4,
            {"emitter": emitter(rate=0, burstCount=60, shape="hemisphere", radius=0.08, speedMin=2.0, speedMax=6.5,
                                lifeMin=0.4, lifeMax=1.1, gravity=[0, -7, 0], drag=1.0,
                                sizeOverLife=keys((0, 0.06), (1, 0.0)),
                                colorOverLife=keys((0, (2.2, 1.5, 0.7, 1)), (1, (1.4, 0.3, 0.05, 0))),
                                orient="velocity", stretch=0.5, texture="spark", collide=True, seed=37)},
            position=(burst[0], top + 0.1, burst[2]))
    e.track("particles", "scorch smoke", boom, D,
            {"emitter": emitter(rate=11, rateScale=keys((0, 2.5), (0.4, 1.2), (3.0, 0.2), (3.3, 0)), burstCount=10,
                                shape="cone", radius=0.25, coneAngle=14, speedMin=0.3, speedMax=0.9,
                                lifeMin=1.2, lifeMax=2.1, gravity=[0, 0.35, 0], drag=0.9, turbulence=0.8,
                                spinMin=-25, spinMax=25, sizeOverLife=keys((0, 0.3), (1, 1.3)), sizeRandom=0.35,
                                colorOverLife=keys((0, (0.16, 0.13, 0.12, 0)), (0.15, (0.17, 0.16, 0.16, 0.42)),
                                                   (1, (0.27, 0.27, 0.29, 0))),
                                erosionOverLife=keys((0, 0), (1, 0.8)), softEdge=0.6, shading="lit",
                                texture="puffs", tilesX=4, tilesY=4, flipMode="life", seed=38)},
            blend="alpha", position=(burst[0], top + 0.1, burst[2]))

    # drops fall into the puddle, and each leaves its rings
    pool = (1.5, top, 1.15)
    e.track("decal", "puddle (decal)", 0.2, D,
            {**maps("puddle", "relief", "surface"), "size": [2.0, 0.4, 2.0], "lit": True, "relief": 1.0,
             "softEdge": 0.05, "erosion": keys((0, 0.97), (0.8, 0.72, "smooth"), (5.2, 0.0))},
            blend="alpha", fade=(0.2, out), position=pool, rotation=(0, -25, 0))
    fall, height, every, first = 0.5, 1.6, 0.8, 0.1
    drops = [round(first + every * k, 3) for k in range(9)]
    spots = [(0.06, 0.02), (-0.18, 0.1), (0.2, -0.12), (-0.05, -0.2), (0.26, 0.14), (-0.3, -0.04), (0.08, 0.26),
             (0.34, -0.2), (-0.14, 0.04)]
    over = lambda y: keys(*((max(round(t - first - every / 2, 3), 0), (round(pool[0] + x, 3), round(top + y, 3), round(pool[2] + z, 3)), "step")
                            for t, (x, z) in zip(drops, spots)))
    e.track("particles", "drops", first, 7.6,
            {"emitter": emitter(rate=0, burstCount=1, burstInterval=every, shape="point", speedMin=0, speedMax=0,
                                lifeMin=fall, lifeMax=fall, gravity=[0, round(-2 * height / fall ** 2, 3), 0], drag=0,
                                sizeOverLife=0.05, colorOverLife=keys((0, (0.6, 0.72, 0.85, 0.9))),
                                orient="velocity", stretch=0.5, texture="dot", seed=39)},
            blend="alpha", position=over(height))
    e.track("particles", "drop splash", first + fall, 7.9,
            {"emitter": emitter(rate=0, burstCount=9, burstInterval=every, shape="cone", radius=0.02, coneAngle=38,
                                speedMin=0.6, speedMax=1.5, lifeMin=0.15, lifeMax=0.35, gravity=[0, -7, 0], drag=0.3,
                                sizeOverLife=keys((0, 0.03), (1, 0.01)),
                                colorOverLife=keys((0, (0.6, 0.72, 0.85, 0.85)), (1, (0.6, 0.72, 0.85, 0))),
                                texture="dot", seed=40)}, blend="alpha", position=over(0.02))
    for k, (t, (x, z)) in enumerate(zip(drops, spots)):
        if k == 0:
            continue    # there is no water yet
        lap = 1.5
        size = lambda s: (s, 0.3, s)
        e.track("decal", "ring %d (decal)" % k, round(t + fall, 3), round(t + fall + lap, 3),
                {**maps("ripple", "relief"), "size": [1.0, 1.0, 1.0], "lit": True, "roughness": 0.05,
                 "relief": 1.0},
                blend="alpha", weight=keys((0, 0), (0.08, 0.9), (lap, 0)),
                position=(round(pool[0] + x, 3), top, round(pool[2] + z, 3)),
                scale=keys((0, size(0.08)), (lap, size(0.85))))
    e.track("collider", "ground", 0.0, D, {"shape": "plane", "bounce": 0.35, "friction": 0.3}, position=(0, top, 0))
    e.track("collider", "wall collider", 0.0, D, {"shape": "box", "size": [4.4, 1.9, 0.22], "bounce": 0.3, "friction": 0.3},
            position=(0.15, top + 0.95, wall_z - 0.11))
    e.track("sound", "blast", boom, boom + 2.0, {"file": "../sounds/fire_explosion.wav", "volume": 0.7})
    e.save(os.path.join(dirpath, "surface_decals.fxeffect"))

    charged_strike(dirpath)
    sword_dance(dirpath)


FLOOR = 0.06    # where the top of stone_circle.glb stands, clear of the viewport's ground


def charged_strike(dirpath):
    """11. A game's inputs: `power`, how far the strike was charged, and `team`, its colour.

    Wisps wind into a core, each with a ribbon behind it; then it bursts, and
    what flies out trails light too."""
    e = EffectBuilder("Charged strike", 3.6, background=(0.03, 0.034, 0.045), glow=3.0)
    team = (0.16, 0.5, 1.0)
    core, hit = (0.0, 0.95, 0.0), 1.7
    e.track("mesh", "stone circle", 0.0, 3.6, {"model": "../models/stone_circle.glb"}, blend="alpha", position=(0, FLOOR, 0))
    charge = e.track("light", "charge light", 0.0, hit + 0.05,
                     {"kind": "point", "intensity": keys((0, 0.0), (0.6, 2.5), (hit, 11.0)), "range": 4.5, "flicker": 0.25, "flickerSpeed": 14},
                     tint=team + (1,), position=core)
    flash = e.track("light", "flash", hit, 2.7,
                    {"kind": "point", "intensity": keys((0, 45.0), (0.12, 26.0), (0.45, 7.0), (1.0, 0.0)), "range": 7.0},
                    tint=team + (1,), position=core)
    glow = e.track("particles", "core", 0.0, hit + 0.05,
                   {"emitter": emitter(rate=26, rateScale=keys((0, 0.2), (1.2, 1)), shape="point", speedMin=0, speedMax=0,
                                       lifeMin=0.25, lifeMax=0.4, gravity=[0, 0, 0], drag=0, sizeRandom=0.2, spinMin=-90,
                                       spinMax=90, sizeOverLife=keys((0, 0.1, "smooth"), (0.5, 0.62, "smooth"), (1, 0.2)),
                                       colorOverLife=keys((0, (1, 1, 1, 0)), (0.4, (1, 1, 1, 0.55)), (1, (1, 1, 1, 0))),
                                       texture="glow", seed=3)},
                   fade=(0.5, 0.02), tint=team + (1,), position=core)
    white = e.track("particles", "white heart", 0.35, hit + 0.05,
                    {"emitter": emitter(rate=30, rateScale=keys((0, 0.2), (1.0, 1)), shape="point", speedMin=0, speedMax=0,
                                        lifeMin=0.18, lifeMax=0.25, gravity=[0, 0, 0], drag=0,
                                        sizeOverLife=keys((0, 0.05, "smooth"), (0.5, 0.24, "smooth"), (1, 0.05)),
                                        colorOverLife=keys((0, (1, 1, 1, 0)), (0.4, (1, 1, 1, 0.8)), (1, (1, 1, 1, 0))),
                                        texture="dot", seed=8)},
                    fade=(0.5, 0.0), position=core)
    # the wisps: each runs round the core on a tilted circle that closes in
    wisps = []
    for k in range(4):
        turn, tilt, spin = math.radians(90 * k + 20), math.radians((18, -34, 50, -62)[k]), (1, 1, -1, 1)[k]
        path = []
        for i in range(69):
            t = hit * i / 68
            r = 1.35 * (1 - (i / 68) ** 1.7) + 0.05
            a = turn + spin * (2.2 * t + 2.6 * t * t)
            x, z = r * math.cos(a), r * math.sin(a)
            path.append((round(t, 4), (round(core[0] + x, 4), round(core[1] + x * math.sin(tilt) * 0.8, 4),
                                       round(core[2] + z, 4)), "linear"))
        wisps.append(e.track("ribbon", "wisp %d" % (k + 1), 0.0, hit + 0.25,
                             {"texture": "streak", "trail": 0.5, "width": 0.13,
                              "widthOverTrail": keys((0, 0.35), (0.1, 1), (1, 0.1)),
                              "colorOverTrail": keys((0, (1, 1, 1, 1)), (0.35, (1, 1, 1, 0.75)), (1, (1, 1, 1, 0)))},
                             fade=(0.3, 0.2), tint=team + (1,), position=keys(*path)))
    shards = e.track("particles", "shards", hit, 3.6,
                     {"emitter": emitter(rate=0, burstCount=34, shape="sphere", radius=0.12, speedMin=3.2, speedMax=6.8,
                                         lifeMin=0.55, lifeMax=1.15, gravity=[0, -6.5, 0], drag=1.3, collide=True, bounce=0.35,
                                         sizeOverLife=keys((0, 0.09), (1, 0.0)),
                                         colorOverLife=keys((0, (1, 1, 1, 1)), (1, (1, 1, 1, 0))), texture="dot", seed=12)},
                     tint=team + (1,), position=core)
    trails = e.track("ribbon", "shard trails", hit, 3.6,
                     {"source": "shards", "texture": "streak", "trail": 0.26, "width": 0.1, "particleColor": True,
                      "widthOverTrail": keys((0, 1), (1, 0.0)),
                      "colorOverTrail": keys((0, (1, 1, 1, 1)), (1, (1, 1, 1, 0)))}, tint=team + (1,))
    burst = e.track("particles", "burst", hit, 2.6,
                    {"emitter": emitter(rate=0, burstCount=5, shape="point", speedMin=0, speedMax=0, lifeMin=0.16, lifeMax=0.3,
                                        gravity=[0, 0, 0], drag=0, sizeOverLife=keys((0, 0.5), (0.4, 1.9, "smooth"), (1, 2.3)),
                                        colorOverLife=keys((0, (1, 1, 1, 0.9)), (1, (1, 1, 1, 0))), texture="glow", seed=2)},
                    tint=team + (1,), position=core)
    ring = e.track("decal", "ring (decal)", hit, 2.5, {"texture": "ring", "size": [3.4, 1.0, 3.4], "softEdge": 0.4},
                   fade=(0, 0.6), tint=team + (1,), position=(0, FLOOR, 0),
                   scale=keys((0, (0.1, 1, 0.1), "smooth"), (0.3, (1, 1, 1), "smooth"), (0.8, (1.2, 1, 1.2))))
    e.track("sound", "charge", 0.0, hit, {"file": "../sounds/fire_charge.wav", "volume": 0.5, "pitch": 1.4})
    boom = e.track("sound", "strike", hit, 3.2, {"file": "../sounds/impact.wav", "volume": 0.9})
    e.track("events", "gameplay", 0.0, 3.6, {"events": [{"time": 0.0, "name": "charge", "payload": ""},
                                                        {"time": hit, "name": "strike", "payload": ""}]})
    e.parameter("power", [(charge, "light.intensity", 0.3, 1.0), (flash, "light.intensity", 0.2, 1.0),
                          (glow, "emitter.sizeOverLife", 0.35, 1.0), (white, "emitter.sizeOverLife", 0.4, 1.0),
                          (shards, "emitter.burstCount", 0.2, 1.0), (shards, "emitter.speedMax", 0.5, 1.0),
                          (burst, "emitter.sizeOverLife", 0.35, 1.0), (ring, "track.scale", 0.4, 1.0),
                          (boom, "sound.volume", 0.4, 1.0)] + [(w, "ribbon.width", 0.35, 1.0) for w in wisps])
    e.parameter("team", [(t, "track.tint") for t in [charge, flash, glow, shards, trails, burst, ring] + wisps], color=team)
    e.save(os.path.join(dirpath, "charged_strike.fxeffect"))


def sword_dance(dirpath):
    """12. Ribbons and lights: a sword cuts twice and comes down on the stone. Its edge
    sweeps a band, the sparks draw threads, and the blade lights what it passes."""
    D = 3.4
    e = EffectBuilder("Sword dance", D, background=(0.035, 0.032, 0.045), glow=2.0)
    # when, the way the grip goes and the sword points: turn, tip, twist (degrees)
    poses = [(0.0, (0.0, 1.05, 0.1), (25, 0, 28)), (0.45, (0.05, 1.15, 0.0), (36, 0, 52)),
             (0.68, (0.0, 1.0, 0.15), (-190, 0, -24)), (1.0, (-0.05, 0.95, 0.1), (-200, 0, -30)),
             (1.24, (0.0, 1.1, 0.1), (20, 0, 56)), (1.62, (-0.35, 1.2, 0.2), (-14, 0, 150)),
             (1.8, (-0.15, 0.8, 0.2), (-14, 0, -37)), (2.5, (-0.15, 0.8, 0.2), (-14, 0, -37)),
             (D, (0.0, 1.05, 0.1), (25, 0, 28))]
    cuts = [(0.45, 0.68), (1.0, 1.24), (1.62, 1.8)]
    hit = cuts[-1][1]

    def pose(t):
        for (ta, pa, ra), (tb, pb, rb) in zip(poses, poses[1:]):
            if t <= tb:
                w = (t - ta) / (tb - ta)
                w = w * w if (ta, tb) == cuts[-1] else w * w * (3 - 2 * w)
                return [a + (b - a) * w for a, b in zip(pa, pb)], [a + (b - a) * w for a, b in zip(ra, rb)]
        return list(poses[-1][1]), list(poses[-1][2])

    def along(t, reach):
        """The point `reach` metres up the blade; the track's X points along it."""
        p, (turn, _, tip) = pose(t)
        y, z = math.radians(turn), math.radians(tip)
        d = (math.cos(y) * math.cos(z), math.sin(z), -math.sin(y) * math.cos(z))
        return tuple(round(a + b * reach, 4) for a, b in zip(p, d))

    times = [0.0]
    while times[-1] < D - 1e-6:
        t = times[-1]
        fast = any(a - 1e-6 <= t < b - 1e-6 for a, b in cuts)
        after = min([x for x, _, _ in poses if x > t + 1e-6] + [D])
        times.append(round(min(after, t + (1 / 60 if fast else 0.12)), 4))
    turned = lambda a, b: keys(*[(round(t - a, 4), tuple(round(v, 2) for v in pose(t)[1])) for t in times if a <= t <= b])
    placed = lambda a, b, reach: keys(*[(round(t - a, 4), along(t, reach)) for t in times if a <= t <= b])

    e.track("mesh", "stone circle", 0.0, D, {"model": "../models/stone_circle.glb"}, blend="alpha", position=(0, FLOOR, 0))
    e.track("light", "moon", 0.0, D, {"kind": "spot", "intensity": 40.0, "range": 9.0, "cone": 24, "softness": 0.8},
            tint=(0.45, 0.55, 0.9, 1), position=(-1.6, 4.2, 1.4), rotation=(16, 0, 20))
    e.track("mesh", "sword", 0.0, D, {"model": "../models/sword.glb", "emissive": 0.6}, blend="alpha",
            position=placed(0.0, D, 0.0), rotation=turned(0.0, D))
    heat = keys((0, 2.0), (0.42, 2.5), (0.56, 16), (0.8, 4), (0.97, 3), (1.12, 16), (1.4, 4), (1.6, 5), (1.8, 14), (2.4, 2.5),
                (D, 2.0))
    e.track("light", "blade light", 0.0, D, {"kind": "point", "intensity": heat, "range": 3.4},
            tint=(0.35, 0.8, 1.0, 1), position=placed(0.0, D, 0.95))
    # A band as wide as the edge is long, one for each cut, so that the way
    # back leaves none.
    for i, (a, b) in enumerate(cuts):
        end = b + 0.36
        for name, tex, width, reach, tint, trail in (("sweep", "strands", 0.95, 0.86, (0.25, 0.62, 1.0, 1.0), 0.3),
                                                     ("edge", "streak", 0.16, 1.24, (0.75, 0.95, 1.0, 1.0), 0.26)):
            e.track("ribbon", "%s %d" % (name, i + 1), a, end,
                    {"texture": tex, "facing": "blade", "trail": trail, "width": width,
                     "colorOverTrail": keys((0, (1, 1, 1, 1)), (0.4, (0.8, 0.8, 1, 0.65)), (1, (0.5, 0.4, 1, 0))),
                     "erosionOverTrail": keys((0, 0.0), (0.3, 0.05), (1, 0.6)), "softEdge": 0.35},
                    fade=(0.02, 0.12), tint=tint, position=placed(a, end, reach), rotation=turned(a, end))
    point = along(hit, 1.27)
    e.track("light", "impact light", hit, 2.6,
            {"kind": "point", "intensity": keys((0, 24), (0.1, 15), (0.8, 0.0)), "range": 5.0, "flicker": 0.3, "flickerSpeed": 20},
            tint=(1.0, 0.62, 0.25, 1), position=(point[0], 0.4, point[2]))
    e.track("collider", "ground", 0.0, D, {"shape": "plane", "bounce": 0.4, "friction": 0.3}, position=(0, FLOOR, 0))
    ember = keys((0, (1.0, 0.92, 0.7, 1)), (0.4, (1.0, 0.6, 0.2, 1)), (1, (0.9, 0.2, 0.05, 0)))
    e.track("particles", "sparks", hit, D,
            {"emitter": emitter(rate=0, burstCount=38, shape="hemisphere", radius=0.06, speedMin=1.6, speedMax=5.0, lifeMin=0.4,
                                lifeMax=1.1, gravity=[0, -8, 0], drag=0.7, sizeOverLife=keys((0, 0.045), (1, 0.01)),
                                colorOverLife=ember, texture="dot", seed=31)},
            position=(point[0], FLOOR + 0.05, point[2]))
    e.track("ribbon", "spark trails", hit, D,
            {"source": "sparks", "texture": "streak", "trail": 0.14, "width": 0.05, "particleColor": True,
             "widthOverTrail": keys((0, 1), (1, 0.1)), "colorOverTrail": keys((0, (1, 1, 1, 1)), (1, (1, 0.6, 0.4, 0)))})
    e.track("particles", "dust", hit, 3.2,
            {"emitter": emitter(rate=0, burstCount=16, shape="ring", radius=0.12, coneAngle=65, speedMin=0.6, speedMax=1.5,
                                lifeMin=0.6, lifeMax=1.2, gravity=[0, 0.1, 0], drag=2.6, spinMin=-40, spinMax=40,
                                sizeOverLife=keys((0, 0.16, "smooth"), (1, 0.75)), shading="lit",
                                colorOverLife=keys((0, (0.4, 0.38, 0.36, 0)), (0.15, (0.4, 0.38, 0.36, 0.3)), (1, (0.3, 0.3, 0.32, 0))),
                                texture="billow", tilesX=4, tilesY=4, flipMode="life", seed=17)},
            blend="alpha", position=(point[0], FLOOR + 0.08, point[2]))
    e.track("decal", "scar (decal)", hit, D, {"texture": "scorch", "size": [1.0, 0.4, 1.0]}, blend="alpha", fade=(0.03, 0.6),
            tint=(0.02, 0.018, 0.02, 0.9), position=(point[0], FLOOR, point[2]))
    for i, (a, _) in enumerate(cuts):
        e.track("sound", "swing %d" % (i + 1), max(0.0, a - 0.05), a + 1.0,
                {"file": "../sounds/whoosh.wav", "volume": 0.6, "pitch": 1.7 + 0.15 * i})
    e.track("sound", "impact", hit, D, {"file": "../sounds/impact.wav", "volume": 0.8})
    e.track("events", "gameplay", 0.0, D, {"events": [{"time": a + 0.1, "name": "hit", "payload": "cut=%d" % (i + 1)}
                                                      for i, (a, _) in enumerate(cuts)]})
    e.save(os.path.join(dirpath, "sword_dance.fxeffect"))


def main():
    for d in ("models", "sounds", "effects"):
        os.makedirs(os.path.join(ROOT, d), exist_ok=True)
    crystal(os.path.join(ROOT, "models", "crystal.glb"))
    shockwave(os.path.join(ROOT, "models", "shockwave.glb"))
    tentacle(os.path.join(ROOT, "models", "tentacle.glb"))
    shard(os.path.join(ROOT, "models", "shard.glb"))
    orb(os.path.join(ROOT, "models", "orb.glb"))
    orb_heat(os.path.join(ROOT, "models", "orb_heat.glb"))
    brazier(os.path.join(ROOT, "models", "brazier.glb"))
    coals(os.path.join(ROOT, "models", "coals.glb"))
    spout(os.path.join(ROOT, "models", "spout.glb"))
    tank_glass(os.path.join(ROOT, "models", "tank_glass.glb"))
    tank(os.path.join(ROOT, "models", "tank.glb"))
    plinth(os.path.join(ROOT, "models", "plinth.glb"))
    rock(os.path.join(ROOT, "models", "rock.glb"))
    wall(os.path.join(ROOT, "models", "wall.glb"))
    floor(os.path.join(ROOT, "models", "floor.glb"))
    sword(os.path.join(ROOT, "models", "sword.glb"))
    stone_circle(os.path.join(ROOT, "models", "stone_circle.glb"))
    decal_maps.write(os.path.join(ROOT, "textures"))
    impact(os.path.join(ROOT, "sounds", "impact.wav"))
    whoosh(os.path.join(ROOT, "sounds", "whoosh.wav"))
    sparkle(os.path.join(ROOT, "sounds", "sparkle.wav"))
    fire_ignite(os.path.join(ROOT, "sounds", "fire_ignite.wav"))
    fire_charge(os.path.join(ROOT, "sounds", "fire_charge.wav"))
    torch_wind(os.path.join(ROOT, "sounds", "torch_wind.wav"))
    fire_explosion(os.path.join(ROOT, "sounds", "fire_explosion.wav"))
    effects(os.path.join(ROOT, "effects"))
    print("samples written to", os.path.abspath(ROOT))


if __name__ == "__main__":
    main()
