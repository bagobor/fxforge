#pragma once

// WGSL for SceneRenderer: fxforge's fx.slang (lines, meshes, decals,
// sprites, mesh particles) ported by hand, plus "body", vsd-render's lighting for the solid
// meshes the native vsd backend draws. Keep the fx.slang parts in step with
// fxforge's src/render/shaders/fx.slang.

namespace fx::web {

inline constexpr const char* kSceneWgsl = R"wgsl(
struct Camera {
	viewProj: mat4x4f,
	camPos: vec4f,
	camRight: vec4f,
	camUp: vec4f,
	lightDir: vec4f,	// xyz: towards the key light (fx.slang's lighting)
	lightPos: vec4f,	// body: the key light's position, w its intensity
	lightColor: vec4f,	// body: rgb
	ambient: vec4f,		// body: rgb, w intensity
	fog: vec4f,			// body: linear sky colour, w density
	sky: vec4f,			// rgb: the display colour behind the effect, for what decals mirror
};
@group(0) @binding(0) var<uniform> cam: Camera;
@group(0) @binding(1) var<storage, read> joints: array<mat4x4f>;

// fx.slang's push block: MeshPush or ParticlePush, one 256-byte slot a draw,
// with a decal's DecalBlock after it.
struct Push { v: array<vec4f, 8>, decal: array<vec4f, 7> };
@group(0) @binding(2) var<uniform> pc: Push;

@group(1) @binding(0) var baseTex: texture_2d<f32>;
@group(1) @binding(1) var baseSampler: sampler;

fn meshModel() -> mat4x4f { return mat4x4f(pc.v[0], pc.v[1], pc.v[2], pc.v[3]); }
fn meshColor() -> vec4f { return pc.v[4]; }
fn meshEmissive() -> vec4f { return pc.v[5]; }
fn meshInfo() -> vec4i { return bitcast<vec4i>(pc.v[6]); }

fn batchTint() -> vec4f { return pc.v[0]; }
fn batchParams() -> vec4f { return pc.v[1]; }
fn batchUp() -> vec4f { return pc.v[2]; }
fn batchAtlas() -> vec4f { return pc.v[3]; }
fn batchBase() -> vec4f { return pc.v[4]; }

const BLEND_PREMULTIPLIED = 2;
const BLEND_MULTIPLY = 3;
const BLEND_SCREEN = 4;
const BLEND_CUTOUT = 6;
const kCutoutAlpha = 0.5;

const ORIENT_VELOCITY = 1;
const ORIENT_HORIZONTAL = 2;
const ORIENT_VERTICAL = 3;
const SHADING_UNLIT = 0;
const SHADING_LIT = 1;

fn shade(base: vec3f, n: vec3f, v: vec3f, specular: f32) -> vec3f {
	let l = normalize(cam.lightDir.xyz);
	let diffuse = max(dot(n, l), 0.0);
	let sky = 0.5 + 0.5 * n.y;
	let h = normalize(l + v);
	let spec = pow(max(dot(n, h), 0.0), 32.0) * specular;
	return base * (0.25 + 0.2 * sky + 0.85 * diffuse) + vec3f(spec);
}

fn rolloff(rgb: vec3f) -> vec3f {
	let peak = max(rgb.r, max(rgb.g, rgb.b));
	if (peak > 1.0) {
		return mix(rgb / peak, vec3f(1.0), 0.3 * clamp((peak - 1.0) / 2.0, 0.0, 1.0));
	}
	return rgb;
}

fn eroded(value: f32, erosion: f32, edgeIn: f32) -> f32 {
	let edge = max(edgeIn, 1e-4);
	let start = erosion * (1.0 + edge) - edge;
	return smoothstep(start, start + edge, value);
}

fn blendOutput(c: vec4f, mode: i32) -> vec4f {
	if (mode == BLEND_PREMULTIPLIED || mode == BLEND_SCREEN) { return vec4f(c.rgb * c.a, c.a); }
	if (mode == BLEND_CUTOUT) { return vec4f(c.rgb, 1.0); }
	if (mode == BLEND_MULTIPLY) { return vec4f(mix(vec3f(1.0), c.rgb, c.a), 1.0); }
	return c;
}

fn cellNoise(p: vec3f) -> f32 {
	let c = floor(p * 14.0);
	return fract(sin(dot(c, vec3f(12.9898, 78.233, 37.719))) * 43758.5453);
}

fn rotateQ(q: vec4f, v: vec3f) -> vec3f {
	return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

fn skinMatrix(jointIndices: vec4u, weights: vec4f) -> mat4x4f {
	let info = meshInfo();
	if (info.x < 0) {
		return mat4x4f(vec4f(1.0, 0.0, 0.0, 0.0), vec4f(0.0, 1.0, 0.0, 0.0), vec4f(0.0, 0.0, 1.0, 0.0), vec4f(0.0, 0.0, 0.0, 1.0));
	}
	// a glTF file may name joints its skin doesn't have
	let j = min(vec4i(jointIndices), vec4i(info.z - 1)) + info.x;
	return weights.x * joints[j.x] + weights.y * joints[j.y] + weights.z * joints[j.z] + weights.w * joints[j.w];
}

// ---- lines

struct LineIn {
	@location(0) pos: vec3f,
	@location(1) color: vec4f,
};
struct LineOut {
	@builtin(position) pos: vec4f,
	@location(0) color: vec4f,
};

@vertex fn lineVS(i: LineIn) -> LineOut {
	var o: LineOut;
	o.color = i.color;
	o.pos = cam.viewProj * vec4f(i.pos, 1.0);
	return o;
}

@fragment fn lineFS(i: LineOut) -> @location(0) vec4f {
	return i.color;
}

// ---- meshes

struct MeshIn {
	@location(0) pos: vec3f,
	@location(1) normal: vec3f,
	@location(2) uv: vec2f,
	@location(3) joints: vec4u,
	@location(4) weights: vec4f,
};
struct MeshOut {
	@builtin(position) pos: vec4f,
	@location(0) normal: vec3f,
	@location(1) uv: vec2f,
	@location(2) world: vec3f,
};

@vertex fn meshVS(i: MeshIn) -> MeshOut {
	let m = meshModel() * skinMatrix(i.joints, i.weights);
	let world = m * vec4f(i.pos, 1.0);
	var o: MeshOut;
	o.normal = mat3x3f(m[0].xyz, m[1].xyz, m[2].xyz) * i.normal;
	o.uv = i.uv;
	o.world = world.xyz;
	o.pos = cam.viewProj * world;
	return o;
}

// Only the depth, for what lies in front of the liquid.
@fragment fn solidFS(i: MeshOut) {
	let alpha = textureSample(baseTex, baseSampler, i.uv).a * meshColor().a;
	if (meshInfo().y == BLEND_CUTOUT && alpha < kCutoutAlpha) { discard; }
}

@fragment fn meshFS(i: MeshOut) -> @location(0) vec4f {
	let base = textureSample(baseTex, baseSampler, i.uv) * meshColor();
	let info = meshInfo();
	let emissive = meshEmissive();
	if (info.y == BLEND_CUTOUT && base.a < kCutoutAlpha) { discard; }
	var rgb: vec3f;
	if (emissive.w > 0.5) {
		rgb = base.rgb;
	} else {
		var n = normalize(i.normal);
		let v = normalize(cam.camPos.xyz - i.world);
		if (dot(n, v) < 0.0) { n = -n; }
		rgb = shade(base.rgb, n, v, 0.25);
	}
	rgb = rolloff(rgb + emissive.rgb);
	return blendOutput(vec4f(rgb, base.a), info.y);
}

// ---- body: the solid meshes, lit as vsd-render lights them (one point light
// with its falloff, GGX at roughness 0.55, a two-tone ambient, distance fog),
// then vsd's Reinhard tonemap and the sRGB encode its swapchain does. The
// colour push is the linear albedo (base colour times the linear tint).

const kPi = 3.14159265;
const kRoughness = 0.55;

fn fresnel(cosTheta: f32, f0: vec3f) -> vec3f {
	return f0 + (1.0 - f0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

fn environment(d: vec3f) -> vec3f {
	let t = clamp(d.y * 0.5 + 0.5, 0.0, 1.0);
	return mix(cam.fog.rgb * 1.5, cam.ambient.rgb, t) * cam.ambient.w;
}

fn srgbEncode(c: vec3f) -> vec3f {
	let lo = c * 12.92;
	let hi = 1.055 * pow(c, vec3f(1.0 / 2.4)) - 0.055;
	return select(hi, lo, c <= vec3f(0.0031308));
}

@fragment fn bodyFS(i: MeshOut) -> @location(0) vec4f {
	let albedo = (textureSample(baseTex, baseSampler, i.uv) * meshColor()).rgb;
	var n = normalize(i.normal);
	let toEye = cam.camPos.xyz - i.world;
	let v = normalize(toEye);
	if (dot(n, v) < 0.0) { n = -n; }
	let ndotv = max(dot(n, v), 1e-4);
	let f0 = vec3f(0.04);

	let toLight = cam.lightPos.xyz - i.world;
	let dist = length(toLight);
	let l = toLight / max(dist, 1e-4);
	let h = normalize(l + v);
	let ndotl = max(dot(n, l), 0.0);
	let ndoth = max(dot(n, h), 0.0);
	let vdoth = max(dot(v, h), 0.0);
	let atten = cam.lightPos.w / (1.0 + 0.014 * dist + 0.0007 * dist * dist);

	let a = kRoughness * kRoughness;
	let a2 = a * a;
	let dd = ndoth * ndoth * (a2 - 1.0) + 1.0;
	let D = a2 / (kPi * dd * dd);
	let k = (kRoughness + 1.0) * (kRoughness + 1.0) / 8.0;
	let G = (ndotv / (ndotv * (1.0 - k) + k)) * (ndotl / (ndotl * (1.0 - k) + k));
	let F = fresnel(vdoth, f0);
	let specular = (D * G * F) / max(4.0 * ndotv * ndotl, 1e-4);
	let kD = 1.0 - F;
	let direct = (kD * albedo / kPi + specular) * cam.lightColor.rgb * atten * ndotl;

	let ambient = environment(n) * albedo
		+ environment(reflect(-v, n)) * fresnel(ndotv, f0) * (1.0 - kRoughness * 0.7);
	var color = ambient + direct;
	let fogAmount = 1.0 - exp(-cam.fog.w * length(toEye));
	color = mix(color, cam.fog.rgb, clamp(fogAmount, 0.0, 1.0));
	color = color / (color + vec3f(1.0));
	return vec4f(srgbEncode(color), 1.0);
}

// ---- decals: a mesh, or the ground square, drawn again and showing a texture
// projected from a box. No texture has mipmaps, so level 0 is what fx.slang's
// SampleGrad reads.

@group(2) @binding(0) var reliefTex: texture_2d<f32>;
@group(2) @binding(1) var surfaceTex: texture_2d<f32>;
@group(2) @binding(2) var glowTex: texture_2d<f32>;

// How far a decal's surface is pulled towards the camera, as a share of the
// distance: enough to win the depth test against the surface it lies on.
const kDecalPull = 0.001;
const DECAL_LIT = 8;
const DECAL_RELIEF = 16;	// each: there is such a map
const DECAL_SURFACE = 32;
const DECAL_GLOW = 64;

fn decalRow(i: i32) -> vec4f { return pc.decal[i]; }	// world -> the decal's unit box
fn decalColor() -> vec4f { return pc.decal[3]; }
fn decalParams() -> vec4f { return pc.decal[4]; }	// x: blend mode + DECAL_ flags, y: erosion, z: edge width, w: cos(max slope)
fn decalTile() -> vec4f { return pc.decal[5]; }		// xy: the tile's corner, zw: its size, in texture space
fn decalSurface() -> vec4f { return pc.decal[6]; }	// x: relief, y: depth in metres, z: roughness, w: glow

struct DecalOut {
	@builtin(position) pos: vec4f,
	@location(0) normal: vec3f,
	@location(1) world: vec3f,
};

@vertex fn decalVS(i: MeshIn) -> DecalOut {
	let m = meshModel() * skinMatrix(i.joints, i.weights);
	let world = m * vec4f(i.pos, 1.0);
	var o: DecalOut;
	o.normal = mat3x3f(m[0].xyz, m[1].xyz, m[2].xyz) * i.normal;
	o.world = world.xyz;
	o.pos = cam.viewProj * vec4f(mix(world.xyz, cam.camPos.xyz, kDecalPull), 1.0);
	return o;
}

fn toLinear(c: vec3f) -> vec3f { return pow(max(c, vec3f(0.0)), vec3f(2.2)); }
fn toDisplay(c: vec3f) -> vec3f { return pow(max(c, vec3f(0.0)), vec3f(1.0 / 2.2)); }

fn mirrored(r: vec3f, rough: f32) -> vec3f {
	let room = toLinear(cam.sky.rgb);
	let above = room * 1.5 + vec3f(0.34, 0.42, 0.52);
	let below = room * 0.5 + vec3f(0.015, 0.018, 0.022);
	var c = mix(below, above, smoothstep(-0.25 - rough, 0.85 + rough, r.y));
	let lamp = smoothstep(0.80 - 0.5 * rough, 0.95, dot(r, normalize(cam.lightDir.xyz)));
	c += vec3f(1.5, 1.45, 1.35) * lamp * (1.0 - rough);
	let ceiling = r.xz / max(r.y, 0.05);
	let lampAt = abs(fract(ceiling * vec2f(0.62, 0.34) + vec2f(0.8, 0.1)) - 0.5);
	let soft = 0.05 + 0.4 * rough;
	// 1 - smoothstep: its edges must rise here
	let lamps = (1.0 - smoothstep(0.10 - soft, 0.10 + soft, lampAt.x)) * (1.0 - smoothstep(0.36 - soft, 0.36 + soft, lampAt.y));
	return c + vec3f(3.0, 3.3, 3.7) * mix(lamps, 0.25, rough) * smoothstep(0.08, 0.4, r.y) * (1.0 - rough);
}

fn shadeSurface(base: vec3f, n: vec3f, v: vec3f, occlusion: f32, rough: f32, metal: f32, open: f32) -> vec3f {
	let l = normalize(cam.lightDir.xyz);
	let h = normalize(l + v);
	let nl = max(dot(n, l), 0.0) * open;
	let nv = max(dot(n, v), 1e-3);
	let sky = 0.5 + 0.5 * n.y;
	let diffuse = base * (1.0 - metal) * ((0.25 + 0.2 * sky) * occlusion + 0.85 * nl);

	let f0 = mix(vec3f(0.04), toLinear(base), metal);
	let a = max(rough * rough, 0.012);
	let nh = max(dot(n, h), 0.0);
	let d = nh * nh * (a * a - 1.0) + 1.0;
	let k = 0.5 * a;
	let glint = a * a / (3.14159 * d * d) / (4.0 * mix(nv, 1.0, k) * mix(max(nl, 1e-3), 1.0, k));
	let fh = f0 + (1.0 - f0) * pow(clamp(1.0 - dot(v, h), 0.0, 1.0), 5.0);
	let fr = f0 + (max(vec3f(1.0 - rough), f0) - f0) * pow(max(1.0 - nv, 0.0), 5.0);
	let shine = fh * min(glint, 60.0) * nl * 2.0
		+ fr * mirrored(reflect(-v, n), rough) * occlusion * mix(1.0, 0.35, rough);
	return toDisplay(toLinear(diffuse) + shine);
}

// Half a texel of a picture, over the tile: sampling closer to the tile's border
// would mix in the next tile. A decal's picture and maps differ in size.
fn borderOf(picture: texture_2d<f32>) -> vec2f {
	return 0.5 / (vec2f(textureDimensions(picture)) * decalTile().zw);
}

fn inTile(uv: vec2f, border: vec2f) -> vec2f {
	let tile = decalTile();
	return tile.xy + clamp(uv, border, 1.0 - border) * tile.zw;
}

fn reliefDepth(uv: vec2f, border: vec2f) -> f32 {
	return 1.0 - textureSampleLevel(reliefTex, baseSampler, inTile(uv, border), 0.0).a;
}

fn slide(dir: vec3f, n: vec3f) -> vec2f {
	let along = (dir - n * dot(dir, n)) / max(abs(dot(dir, n)), 0.2);
	return vec2f(dot(decalRow(0).xyz, along), dot(decalRow(2).xyz, along));
}

@fragment fn decalFS(i: DecalOut) -> @location(0) vec4f {
	let row0 = decalRow(0);
	let row1 = decalRow(1);
	let row2 = decalRow(2);
	let params = decalParams();
	let shape = decalSurface();
	let world = vec4f(i.world, 1.0);
	let p = vec3f(dot(row0, world), dot(row1, world), dot(row2, world));
	if (any(abs(p) > vec3f(0.5))) { discard; }
	let bits = i32(params.x + 0.5);
	let mode = bits & 7;
	let lit = (bits & DECAL_LIT) != 0;
	let hasRelief = (bits & DECAL_RELIEF) != 0;
	let hasSurface = (bits & DECAL_SURFACE) != 0;
	let glows = (bits & DECAL_GLOW) != 0;

	var n = normalize(i.normal);
	let v = normalize(cam.camPos.xyz - i.world);
	if (dot(n, v) < 0.0) { n = -n; }
	// Surfaces turned too far from the projector would only get a smear, and
	// the box's top and bottom end softly.
	let facing = dot(n, normalize(row1.xyz));
	let fade = smoothstep(params.w - 0.1, params.w, facing) * (1.0 - smoothstep(0.4, 0.5, abs(p.y)));

	let reliefBorder = borderOf(reliefTex);
	var uv = p.xz + 0.5;	// the texture's top is -Z

	// Depth: follow the view ray down into the relief to where it lands, then
	// look from there to the light.
	var open = 1.0;
	if (hasRelief && shape.y > 0.0) {
		let whole = slide(-v, n) * shape.y;	// over the tile, from top to bottom
		let steps = i32(mix(40.0, 14.0, clamp(dot(n, v), 0.0, 1.0)));
		let stride = 1.0 / f32(steps);
		var at = 0.0;
		for (var s = 0; s < steps; s++) {
			if (reliefDepth(uv + whole * at, reliefBorder) <= at) { break; }
			at += stride;
		}
		// it went under within the last step: halve that down
		var above = max(at - stride, 0.0);
		for (var s = 0; s < 5; s++) {
			let mid = 0.5 * (above + at);
			if (reliefDepth(uv + whole * mid, reliefBorder) > mid) { above = mid; } else { at = mid; }
		}
		uv += whole * at;
		// The view left the tile under the surface: the decal ends here, or its
		// border would be drawn out.
		if (any(abs(uv - 0.5) > vec2f(0.5))) { discard; }
		if (lit) {
			let up = slide(normalize(cam.lightDir.xyz), n) * shape.y;
			var block = 0.0;
			for (var s = 1; s <= 10; s++) {
				let rise = at * f32(s) / 10.0;
				let gap = (at - rise) - reliefDepth(uv + up * rise, reliefBorder);
				block = max(block, gap / (0.15 + rise));
			}
			open = 1.0 - clamp(block * 2.5, 0.0, 1.0);
		}
	}

	var t = textureSampleLevel(baseTex, baseSampler, inTile(uv, borderOf(baseTex)), 0.0);
	var surface = vec4f(1.0, 1.0, 0.0, 1.0);
	if (hasSurface) { surface = textureSampleLevel(surfaceTex, baseSampler, inTile(uv, borderOf(surfaceTex)), 0.0); }
	let left = eroded(t.a * surface.a, params.y, params.z);
	t.a *= left;
	var c = t * decalColor();
	let rough = surface.g * shape.z;
	if (lit) {
		if (hasRelief || hasSurface || rough < 1.0) {
			var bent = n;
			if (hasRelief) {
				let m = textureSampleLevel(reliefTex, baseSampler, inTile(uv, reliefBorder), 0.0).rgb * (255.0 / 127.0) - 128.0 / 127.0;
				let right = row0.xyz - n * dot(row0.xyz, n);
				let top = n * dot(row2.xyz, n) - row2.xyz;
				bent = normalize(right / max(length(right), 1e-6) * m.x * shape.x
					+ top / max(length(top), 1e-6) * m.y * shape.x + n * max(m.z, 0.05));
			}
			c = vec4f(shadeSurface(c.rgb, bent, v, surface.r, rough, surface.b, open), c.a);
		} else {
			c = vec4f(shade(c.rgb, n, v, 0.0), c.a);
		}
	}
	var glow = vec3f(0.0);
	if (glows) { glow = textureSampleLevel(glowTex, baseSampler, inTile(uv, borderOf(glowTex)), 0.0).rgb * shape.w; }
	c.a *= fade;
	// Over paint the glow adds light of its own, where the picture is clear
	// too. The other modes have one colour, and it joins that.
	if (glows && mode == BLEND_PREMULTIPLIED) {
		glow *= decalColor().a * fade * left;
		if (max(c.a, max(glow.r, max(glow.g, glow.b))) <= 0.002) { discard; }
		return vec4f(rolloff(rolloff(c.rgb) * c.a + glow), c.a);
	}
	c = vec4f(rolloff(c.rgb + glow), c.a);
	if (select(c.a <= 0.002, c.a < kCutoutAlpha, mode == BLEND_CUTOUT)) { discard; }
	return blendOutput(c, mode);
}

// ---- sprites

struct ParticleIn {
	@builtin(vertex_index) vertex: u32,
	@location(0) posSize: vec4f,
	@location(1) color: vec4f,
	@location(2) velRot: vec4f,
	@location(3) extra: vec4f,
};
struct ParticleOut {
	@builtin(position) pos: vec4f,
	@location(0) uv: vec2f,
	@location(1) color: vec4f,
	@location(2) tile: vec4f,
	@location(3) erosion: f32,
	@location(4) right: vec3f,
	@location(5) up: vec3f,
	@location(6) world: vec3f,
};

@vertex fn particleVS(i: ParticleIn) -> ParticleOut {
	var corners = array<vec2f, 6>(vec2f(-1.0, -1.0), vec2f(1.0, -1.0), vec2f(1.0, 1.0), vec2f(-1.0, -1.0), vec2f(1.0, 1.0), vec2f(-1.0, 1.0));
	let c = corners[i.vertex];
	let atlas = batchAtlas();
	let up4 = batchUp();
	let params = batchParams();
	var o: ParticleOut;
	o.uv = vec2f(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);
	o.color = i.color * batchTint();
	o.erosion = i.extra.y;
	let tiles = max(atlas.xy, vec2f(1.0));
	let tile = floor(i.extra.x + 0.5);
	o.tile = vec4f(vec2f(tile - tiles.x * floor(tile / tiles.x), floor(tile / tiles.x)) / tiles, 1.0 / tiles);

	var pos = i.posSize.xyz;
	let size = i.posSize.w * 0.5;
	let vel = i.velRot.xyz;
	let orient = i32(params.z + 0.5);
	let viewDir = normalize(pos - cam.camPos.xyz);

	var right = cam.camRight.xyz * size;
	var up = cam.camUp.xyz * size;
	var spin = 0.0;
	if (orient == ORIENT_VELOCITY) {
		let along = vel - dot(vel, viewDir) * viewDir;
		let speed = length(along);
		if (speed > 1e-4) {
			let axis = along / speed;
			right = normalize(cross(axis, viewDir)) * size;
			up = axis * size * (1.0 + params.x * length(vel));
		} else {
			spin = i.velRot.w;
		}
	} else if (orient == ORIENT_HORIZONTAL) {
		let n = up4.xyz;
		var q = vec4f(1.0, 0.0, 0.0, 0.0);
		if (n.y >= -0.9999) { q = normalize(vec4f(n.z, 0.0, -n.x, 1.0 + n.y)); }
		right = rotateQ(q, vec3f(0.0, 0.0, 1.0)) * size;
		up = rotateQ(q, vec3f(1.0, 0.0, 0.0)) * size;
		spin = i.velRot.w;
	} else if (orient == ORIENT_VERTICAL) {
		let axis = up4.xyz;
		let side = cross(axis, viewDir);
		let len = length(side);
		if (len > 1e-4) { right = side / len * size; } else { right = cam.camRight.xyz * size; }
		up = axis * size;
	} else {
		spin = i.velRot.w;
	}
	if (spin != 0.0) {
		let a = radians(spin);
		let s = sin(a);
		let co = cos(a);
		let r0 = right;
		right = r0 * co + up * s;
		up = up * co - r0 * s;
	}
	pos += right * c.x + up * c.y;
	o.right = right;
	o.up = up;
	o.world = pos;
	o.pos = cam.viewProj * vec4f(pos, 1.0);
	return o;
}

@fragment fn particleFS(i: ParticleOut) -> @location(0) vec4f {
	let atlas = batchAtlas();
	let params = batchParams();
	let dims = vec2f(textureDimensions(baseTex));
	let inset = 0.5 / (dims * i.tile.zw);
	let uv = select(i.uv, clamp(i.uv, inset, 1.0 - inset), atlas.x * atlas.y > 1.5);
	var t = textureSample(baseTex, baseSampler, i.tile.xy + uv * i.tile.zw);
	let mode = i32(params.y + 0.5);
	let shading = i32(params.w + 0.5);
	let textureAlpha = t.a;
	let erosion = eroded(t.a, i.erosion, atlas.z);
	t.a *= erosion;
	var c = t * i.color;

	if (shading != SHADING_UNLIT) {
		let p = vec2f(i.uv.x, 1.0 - i.uv.y) * 2.0 - 1.0;
		let z = sqrt(max(1.0 - dot(p, p), 0.0));
		let v = normalize(cam.camPos.xyz - i.world);
		let right = normalize(i.right);
		let up = normalize(i.up);
		var face = normalize(cross(right, up));
		if (dot(face, v) < 0.0) { face = -face; }
		let n = normalize(right * p.x + up * p.y + face * z);
		if (shading == SHADING_LIT) {
			c = vec4f(shade(c.rgb, n, v, 0.0) + c.rgb * batchUp().w, c.a);
		} else {
			let rim = pow(1.0 - max(dot(n, v), 0.0), 1.2);
			let ball = 1.0 - smoothstep(0.94, 1.0, length(p));
			c = vec4f(c.rgb * (1.0 + batchUp().w), i.color.a * erosion * ball * mix(0.12 * textureAlpha, 1.0, rim));
		}
	}
	if (select(c.a <= 0.002, c.a < kCutoutAlpha, mode == BLEND_CUTOUT)) { discard; }
	return blendOutput(c, mode);
}

// ---- mesh particles

struct ParticleMeshIn {
	@location(0) pos: vec3f,
	@location(1) normal: vec3f,
	@location(2) uv: vec2f,
	@location(3) posSize: vec4f,
	@location(4) color: vec4f,
	@location(5) rotation: vec4f,
	@location(6) extra: vec4f,
};
struct ParticleMeshOut {
	@builtin(position) pos: vec4f,
	@location(0) normal: vec3f,
	@location(1) uv: vec2f,
	@location(2) world: vec3f,
	@location(3) color: vec4f,
	@location(4) local: vec4f,
};

@vertex fn particleMeshVS(i: ParticleMeshIn) -> ParticleMeshOut {
	// The node's rows: v * M with rows as columns is the rows times v.
	let rows = mat3x3f(pc.v[5].xyz, pc.v[6].xyz, pc.v[7].xyz);
	let offset = vec3f(pc.v[5].w, pc.v[6].w, pc.v[7].w);
	let local = i.pos * rows + offset;
	let world = i.posSize.xyz + rotateQ(i.rotation, local * i.posSize.w);
	var o: ParticleMeshOut;
	o.normal = rotateQ(i.rotation, i.normal * rows);
	o.uv = i.uv;
	o.world = world;
	o.color = i.color * batchTint() * batchBase();
	o.local = vec4f(local + i.extra.z * 7.0, i.extra.y);
	o.pos = cam.viewProj * vec4f(world, 1.0);
	return o;
}

@fragment fn particleMeshFS(i: ParticleMeshOut) -> @location(0) vec4f {
	var c = textureSample(baseTex, baseSampler, i.uv) * i.color;
	let params = batchParams();
	let mode = i32(params.y + 0.5);
	let shading = i32(params.w + 0.5);
	if (i.local.w > 0.0) {
		if (eroded(cellNoise(i.local.xyz), i.local.w, batchAtlas().z) < 0.5) { discard; }
	}
	if (shading != SHADING_UNLIT) {
		var n = normalize(i.normal);
		let v = normalize(cam.camPos.xyz - i.world);
		if (dot(n, v) < 0.0) { n = -n; }
		if (shading == SHADING_LIT) {
			c = vec4f(shade(c.rgb, n, v, 0.25) + c.rgb * batchUp().w, c.a);
		} else {
			let rim = pow(1.0 - max(dot(n, v), 0.0), 1.5);
			c = vec4f(c.rgb * (1.0 + batchUp().w), c.a * (0.12 + 0.88 * rim));
		}
	}
	c = vec4f(rolloff(c.rgb), c.a);
	if (select(c.a <= 0.002, c.a < kCutoutAlpha, mode == BLEND_CUTOUT)) { discard; }
	return blendOutput(c, mode);
}
)wgsl";

} // namespace fx::web
