"""The pictures of samples/textures: decals with a colour, a relief, a surface and a glow map.

gen_samples.py calls write(). Plain Python with no packages, and the same
bytes on each run. A map is a list of rows, top row first.

The maps, as README's Decals section describes them:
  colour   rgb, a: how much it covers
  relief   rgb: normal, +Y to the picture's top; a: height, 1 at the surface
  surface  r: occlusion, g: roughness, b: metal; a: what erosion takes last
  glow     rgb
"""
import math
import os
import random
import struct
import zlib


def clamp(v, lo=0.0, hi=1.0):
    return lo if v < lo else hi if v > hi else v


def smooth(a, b, v):
    t = clamp((v - a) / (b - a))
    return t * t * (3 - 2 * t)


def mix(a, b, t):
    return a + (b - a) * t


def save(path, rows):
    """Writes rows of RGBA texels in 0..1. The Up filter halves the size of smooth maps."""
    raw = bytearray()
    before = bytes(len(rows[0]) * 4)
    for row in rows:
        line = bytes(int(clamp(c) * 255 + 0.5) for texel in row for c in texel)
        raw.append(2)
        raw += bytes((a - b) & 255 for a, b in zip(line, before))
        before = line

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", struct.pack(">IIBBBBB", len(rows[0]), len(rows), 8, 6, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def noise(n, cells, seed):
    """Value noise, n x n, 0..1, with `cells` bumps across."""
    rnd = random.Random(seed)
    g = [[rnd.random() for _ in range(cells + 1)] for _ in range(cells + 1)]
    at = []
    for x in range(n):
        f = (x + 0.5) / n * cells
        k = int(f)
        t = f - k
        at.append((k, t * t * t * (t * (t * 6 - 15) + 10)))  # no creases in the normals
    out = []
    for k, t in at:
        line = [mix(a, b, t) for a, b in zip(g[k], g[k + 1])]
        out.append([line[i] + (line[i + 1] - line[i]) * u for i, u in at])
    return out


def fbm(n, cells, octaves, seed):
    """Noise with finer noise on it, 0..1."""
    out = [[0.0] * n for _ in range(n)]
    weight, total = 1.0, 0.0
    for o in range(octaves):
        layer = noise(n, cells << o, seed + o)
        for row, add in zip(out, layer):
            for x in range(n):
                row[x] += add[x] * weight
        total += weight
        weight *= 0.5
    return [[v / total for v in row] for row in out]


def relief(height, metres, across):
    """Normals and heights of a height field 0..1 that is `metres` deep and `across` wide."""
    n = len(height)
    k = metres / across * n * 0.5
    out = []
    for y in range(n):
        up, row, down = height[max(y - 1, 0)], height[y], height[min(y + 1, n - 1)]
        line = []
        for x in range(n):
            nx = (row[max(x - 1, 0)] - row[min(x + 1, n - 1)]) * k
            ny = (down[x] - up[x]) * k
            s = 0.5 / math.sqrt(nx * nx + ny * ny + 1)
            line.append((0.5 + nx * s, 0.5 + ny * s, 0.5 + s, row[x]))
        out.append(line)
    return out


def ember(h):
    """The colour of rock this hot, 0..1."""
    return (clamp(1.25 * h), clamp(0.62 * h ** 1.7), clamp(0.30 * h ** 3.6))


def molten(folder, n=512, across=3.2, depth=0.12):
    """Ground broken into plates over something molten."""
    rnd = random.Random(41)
    cells = 9
    # one plate's centre per square of a loose grid, finer towards the middle
    seeds = []
    for j in range(-1, cells + 1):
        for i in range(-1, cells + 1):
            x, y = (i + rnd.uniform(0.08, 0.92)) / cells - 0.5, (j + rnd.uniform(0.08, 0.92)) / cells - 0.5
            r = math.hypot(x, y)
            pull = 0.62 + 0.76 * min(r, 0.5)
            seeds.append((x * pull, y * pull, rnd.random(), rnd.uniform(-1, 1), rnd.uniform(-1, 1)))
    size = 12
    near = [[None] * size for _ in range(size)]
    for j in range(size):
        for i in range(size):
            cx, cy = (i + 0.5) / size - 0.5, (j + 0.5) / size - 0.5
            near[j][i] = sorted(seeds, key=lambda s: (s[0] - cx) ** 2 + (s[1] - cy) ** 2)[:12]
    wx, wy = fbm(n, 9, 3, 101), fbm(n, 9, 3, 201)
    grain, stain, hot = fbm(n, 24, 4, 301), fbm(n, 4, 4, 401), fbm(n, 6, 3, 501)

    height = [[1.0] * n for _ in range(n)]
    colour, surface, glow = [], [], []
    for y in range(n):
        crow, srow, grow = [], [], []
        for x in range(n):
            px, py = (x + 0.5) / n - 0.5, (y + 0.5) / n - 0.5
            qx, qy = px + (wx[y][x] - 0.5) * 0.055, py + (wy[y][x] - 0.5) * 0.055
            a = b = None
            da = db = 9.0
            for s in near[min(int((py + 0.5) * size), size - 1)][min(int((px + 0.5) * size), size - 1)]:
                d = (s[0] - qx) ** 2 + (s[1] - qy) ** 2
                if d < da:
                    b, db, a, da = a, da, s, d
                elif d < db:
                    b, db = s, d
            # to the border between the two nearest plates
            edge = (db - da) / (2 * math.hypot(a[0] - b[0], a[1] - b[1]) + 1e-6)
            r = math.hypot(px, py) * 2
            width = mix(0.0125, 0.0018, smooth(0.05, 0.92, r)) * (0.65 + 0.7 * hot[y][x])
            g = grain[y][x]
            wall = smooth(width * 0.35, width + 0.005, edge + (g - 0.5) * 0.004)
            # plates sit a little uneven and lean
            top = 0.90 + 0.05 * a[2] + (a[3] * (qx - a[0]) + a[4] * (qy - a[1])) * 0.9 + (g - 0.5) * 0.07
            top -= 0.10 * (1 - smooth(0, 0.014, edge - width))
            h = clamp(mix(0.0, top, wall))
            height[y][x] = h

            # whole plates end the picture, each at its own distance
            reach = math.hypot(a[0], a[1]) * 2 + (a[2] - 0.5) * 0.22
            rim = smooth(0.80, 0.70, reach) * smooth(1.0, 0.93, r)
            crack = 1 - smooth(width, width + 0.006, edge)
            spread = crack * smooth(1.0, 0.86, r)
            cover = max(rim, spread)
            char = smooth(0.75, 0.1, r) * 0.45 + 0.35 * (1 - smooth(0, 0.03, edge))
            base = mix(0.21, 0.30, stain[y][x]) * (0.72 + 0.56 * g) * (0.86 + 0.28 * a[2])
            base *= (1 - 0.62 * char) * mix(0.25, 1.0, wall)
            crow.append((base * 1.03, base * 0.98, base * 0.95, cover))
            deep = 1 - wall
            shade = mix(0.35, 1.0, smooth(0, 0.02, edge - width * 0.5))
            order = 1 - 0.80 * clamp(r) - 0.16 * smooth(0, 0.035, edge)
            srow.append((shade, 0.72 + 0.26 * g, 0.0, clamp(order, 0.02)))
            heat = smooth(1.02, 0.12, r) * (0.68 + 0.85 * hot[y][x])
            core = deep ** 1.6 * heat
            halo = 0.16 * heat * math.exp(-max(edge - width, 0) * 95) * wall
            grow.append(ember(clamp(core + halo)) + (1.0,))
        colour.append(crow)
        surface.append(srow)
        glow.append(grow)
    save(os.path.join(folder, "molten.png"), colour)
    save(os.path.join(folder, "molten_relief.png"), relief(height, depth, across))
    save(os.path.join(folder, "molten_surface.png"), surface)
    save(os.path.join(folder, "molten_glow.png"), glow)


def puddle(folder, n=384):
    """Still water on the ground with a damp border."""
    shape = fbm(n, 3, 4, 11)
    height = [[0.0] * n for _ in range(n)]
    colour, surface = [], []
    for y in range(n):
        crow, srow = [], []
        for x in range(n):
            px, py = (x + 0.5) / n * 2 - 1, (y + 0.5) / n * 2 - 1
            r = math.hypot(px, py)
            level = 0.86 - r + (shape[y][x] - 0.5) * 0.95
            level = min(level, (1 - max(abs(px), abs(py))) * 3)
            wet = smooth(0.06, 0.085, level)
            damp = smooth(-0.05, 0.05, level)
            # the water's edge bulges; its face is flat, or 8-bit normals would show as steps in what it mirrors
            height[y][x] = wet * (0.5 + 0.5 * smooth(0.06, 0.16, level))
            crow.append((0.022, 0.027, 0.032, mix(0.42 * damp, 0.86, wet)))
            srow.append((1.0, mix(0.62, 0.05, wet), 0.0, clamp(0.12 + level * 1.05, 0.02)))
        colour.append(crow)
        surface.append(srow)
    save(os.path.join(folder, "puddle.png"), colour)
    save(os.path.join(folder, "puddle_relief.png"), relief(height, 0.012, 1.8))
    save(os.path.join(folder, "puddle_surface.png"), surface)


def ripple(folder, n=192):
    """Rings on water, from a drop in the middle."""
    height = [[0.0] * n for _ in range(n)]
    colour = []
    for y in range(n):
        crow = []
        for x in range(n):
            r = math.hypot((x + 0.5) / n * 2 - 1, (y + 0.5) / n * 2 - 1)
            band = smooth(0.12, 0.6, r) * smooth(0.98, 0.72, r)
            height[y][x] = 0.5 + 0.5 * band * math.sin(r * 17)
            crow.append((0.022, 0.027, 0.032, 0.9 * band))
        colour.append(crow)
    save(os.path.join(folder, "ripple.png"), colour)
    save(os.path.join(folder, "ripple_relief.png"), relief(height, 0.005, 0.5))


def bullet_holes(folder, tile=192, across=0.34, depth=0.05):
    """Four hits in concrete, on two rows of two tiles."""
    n = tile * 2
    grain, coarse = fbm(n, 48, 3, 71), fbm(n, 14, 3, 81)
    hits = []
    for k in range(4):
        rnd = random.Random(900 + k)
        # the chipped bowl is a polygon with uneven corners
        corners = 9 + k
        rim = [rnd.uniform(0.30, 0.60) for _ in range(corners)]
        cracks = [(2 * math.pi * (i + rnd.uniform(0.1, 0.9)) / 5, rnd.uniform(0.6, 0.92), rnd.uniform(-0.5, 0.5))
                  for i in range(5)]
        hits.append((rim, cracks, rnd.uniform(0.105, 0.135)))
    height = [[1.0] * n for _ in range(n)]
    colour, surface = [], []
    for y in range(n):
        crow, srow = [], []
        for x in range(n):
            rim, cracks, bore = hits[(y // tile) * 2 + x // tile]
            px, py = (x % tile + 0.5) / tile * 2 - 1, (y % tile + 0.5) / tile * 2 - 1
            g, c = grain[y][x], coarse[y][x]
            r = math.hypot(px, py)
            angle = math.atan2(py, px) % (2 * math.pi)
            f = angle / (2 * math.pi) * len(rim)
            i = int(f) % len(rim)
            lip = mix(rim[i], rim[(i + 1) % len(rim)], f - int(f)) + (c - 0.5) * 0.12
            bowl = smooth(lip, lip * 0.86, r)
            # flakes leave a ledge or two on the way down, each only part of the way round
            slope = clamp((lip - r) / max(lip - bore, 0.05))
            t = slope * 2 + (c - 0.5) * 2.2
            ledge = clamp((math.floor(t) + smooth(0.25, 0.75, t - math.floor(t))) / 2)
            step = clamp(mix(slope, ledge, 0.45))
            h = 1 - bowl * mix(0.14, 0.62, step) - 0.16 * bowl * (g - 0.5) - 0.10 * bowl * (c - 0.5)
            hole = smooth(bore * 1.15, bore * 0.8, r + (c - 0.5) * 0.03)
            h = mix(h, 0.0, hole)
            line = 0.0
            for a, reach, bend in cracks:
                off = (angle - a - bend * r * 0.6 - (c - 0.5) * 0.5 + math.pi) % (2 * math.pi) - math.pi
                thick = 0.022 * (1 - r / reach)
                if thick > 0:
                    line = max(line, smooth(thick + 0.016, thick * 0.4, abs(off) * r) * smooth(reach, reach * 0.75, r))
            line *= 1 - bowl
            h -= 0.35 * line
            height[y][x] = clamp(h)
            # raw concrete is paler than the wall, and lead smears the bore
            raw = 0.50 + 0.20 * (g - 0.5) + 0.14 * (c - 0.5)
            lead = smooth(bore * 2.3, bore, r) * (1 - hole)
            v = mix(raw, 0.15, 0.75 * lead) * (1 - 0.97 * hole)
            v = mix(v, 0.05, line)
            dust = 0.34 * smooth(lip * 1.7, lip, r) * (1 - bowl) * (0.4 + 1.2 * c)
            cover = max(bowl, line * 0.9, dust)
            cover *= smooth(1.0, 0.9, max(abs(px), abs(py)))
            crow.append((v, v * 0.975, v * 0.94, cover))
            srow.append((1 - 0.75 * hole - 0.25 * bowl * slope, mix(0.92, 0.38, lead), 0.85 * lead * smooth(0.45, 0.6, c),
                         1.0))
        colour.append(crow)
        surface.append(srow)
    save(os.path.join(folder, "bullet_holes.png"), colour)
    save(os.path.join(folder, "bullet_holes_relief.png"), relief(height, depth, across * 2))
    save(os.path.join(folder, "bullet_holes_surface.png"), surface)


def scorch(folder, n=384):
    """Soot around a burnt middle with embers left in it."""
    rnd = random.Random(7)
    rays = [rnd.random() for _ in range(47)]
    soot, crust, spots, veins = fbm(n, 6, 5, 21), fbm(n, 26, 3, 31), fbm(n, 9, 3, 51), fbm(n, 22, 3, 61)
    height = [[0.0] * n for _ in range(n)]
    colour, surface, glow = [], [], []
    for y in range(n):
        crow, srow, grow = [], [], []
        for x in range(n):
            px, py = (x + 0.5) / n * 2 - 1, (y + 0.5) / n * 2 - 1
            r = math.hypot(px, py)
            f = (math.atan2(py, px) / (2 * math.pi) % 1.0) * len(rays)
            i = int(f) % len(rays)
            t = f - int(f)
            ray = mix(rays[i], rays[(i + 1) % len(rays)], t * t * (3 - 2 * t))
            s, c = soot[y][x], crust[y][x]
            reach = 0.66 + 0.55 * ray * ray + 0.35 * (s - 0.5)
            cover = smooth(reach, reach * 0.35, r) * (0.75 + 0.5 * (s - 0.3)) * smooth(1.0, 0.88, r)
            burnt = smooth(0.42, 0.12, r + (s - 0.5) * 0.4)
            height[y][x] = clamp(0.5 + (c - 0.5) * (0.35 + 1.1 * burnt))
            v = mix(0.045, 0.02, burnt) + 0.035 * c * burnt
            crow.append((v * 1.05, v, v * 0.95, clamp(cover * 0.96)))
            srow.append((mix(1.0, 0.45 + 0.55 * height[y][x], burnt), mix(0.95, 0.55 + 0.4 * c, burnt), 0.0, 1.0))
            # embers glow along the cracks of the crust, in patches
            patch = burnt * smooth(0.40, 0.66, spots[y][x])
            vein = 1 - abs(veins[y][x] * 2 - 1)
            heat = patch * (smooth(0.86, 1.0, vein) * 0.95 + 0.22 * smooth(0.6, 0.95, vein))
            grow.append(ember(clamp(heat)) + (1.0,))
        colour.append(crow)
        surface.append(srow)
        glow.append(grow)
    save(os.path.join(folder, "scorch.png"), colour)
    save(os.path.join(folder, "scorch_relief.png"), relief(height, 0.03, 1.5))
    save(os.path.join(folder, "scorch_surface.png"), surface)
    save(os.path.join(folder, "scorch_glow.png"), glow)


MAPS = (molten, puddle, ripple, bullet_holes, scorch)


def write(folder):
    os.makedirs(folder, exist_ok=True)
    for make in MAPS:
        make(folder)
