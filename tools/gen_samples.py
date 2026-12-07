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
import sys
import wave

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


def orb(path):
    """A sphere of radius 0.5 with smooth normals."""
    g = Gltf()
    seg, rings, r = 32, 16, 0.5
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
    mat = g.material("orb", (0.16, 0.2, 0.34, 1.0), emissive=(0.02, 0.05, 0.12))
    g.node("orb", mesh=g.mesh("orb", pos, nrm, uv, idx, mat))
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
    def __init__(self, name, duration, loop=True, background=(0.07, 0.075, 0.09)):
        self.e = {"format": "fxforge.effect", "version": 1, "name": name, "duration": duration, "loop": loop,
                  "background": list(background), "tracks": []}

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
    e = EffectBuilder("Arcane burst", 3.0)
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
    e = EffectBuilder("Fire fountain", 2.5)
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
    e = EffectBuilder("Fireball", D, loop=False, background=(0.045, 0.04, 0.045))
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


def main():
    for d in ("models", "sounds", "effects"):
        os.makedirs(os.path.join(ROOT, d), exist_ok=True)
    crystal(os.path.join(ROOT, "models", "crystal.glb"))
    shockwave(os.path.join(ROOT, "models", "shockwave.glb"))
    tentacle(os.path.join(ROOT, "models", "tentacle.glb"))
    shard(os.path.join(ROOT, "models", "shard.glb"))
    orb(os.path.join(ROOT, "models", "orb.glb"))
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
