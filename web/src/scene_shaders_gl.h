#pragma once

// GLSL ES 3.00 for GlSceneRenderer: a port of src/render/shaders/fx.slang and
// fx_web.slang. Change them together. WebGL 2 has no storage buffers and no push
// constants, so the joints come from a float texture (four texels a matrix,
// 256 matrices a row) and the push block is a uniform vec4 array, with the
// mesh push's integer row in its own ivec4 and a decal's block in another array.
//
// Each program is kGl*Common, then the stage's own code.

namespace fx::web {

inline constexpr const char* kGlSceneCommon = R"glsl(#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;

layout(std140) uniform Camera {
	mat4 viewProj;
	vec4 camPos;
	vec4 camRight;
	vec4 camUp;
	vec4 lightDir;		// xyz: towards the key light (fx.slang's lighting)
	vec4 sky;			// rgb: the display colour behind the effect, for what decals mirror
	vec4 lightPos;		// body: the key light's position, w its intensity
	vec4 lightColor;	// body: rgb
	vec4 ambient;		// body: rgb, w intensity
	vec4 fog;			// body: linear sky colour, w density
} cam;

// fx.slang's push block: MeshPush or ParticlePush
uniform vec4 pc[8];
uniform ivec4 pcInfo;	// MeshPush::info

mat4 meshModel() { return mat4(pc[0], pc[1], pc[2], pc[3]); }
vec4 meshColor() { return pc[4]; }
vec4 meshEmissive() { return pc[5]; }
ivec4 meshInfo() { return pcInfo; }

vec4 batchTint() { return pc[0]; }
vec4 batchParams() { return pc[1]; }
vec4 batchUp() { return pc[2]; }
vec4 batchAtlas() { return pc[3]; }
vec4 batchBase() { return pc[4]; }

const int BLEND_PREMULTIPLIED = 2;
const int BLEND_MULTIPLY = 3;
const int BLEND_SCREEN = 4;
const int BLEND_CUTOUT = 6;
const float kCutoutAlpha = 0.5;

const int ORIENT_VELOCITY = 1;
const int ORIENT_HORIZONTAL = 2;
const int ORIENT_VERTICAL = 3;
const int SHADING_UNLIT = 0;
const int SHADING_LIT = 1;

vec3 rotateQ(vec4 q, vec3 v) {
	return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}
)glsl";

inline constexpr const char* kGlSceneVertex = R"glsl(
uniform sampler2D jointTex;

mat4 jointAt(int i) {
	ivec2 p = ivec2((i % 256) * 4, i / 256);
	return mat4(texelFetch(jointTex, p, 0), texelFetch(jointTex, p + ivec2(1, 0), 0),
		texelFetch(jointTex, p + ivec2(2, 0), 0), texelFetch(jointTex, p + ivec2(3, 0), 0));
}

mat4 skinMatrix(uvec4 jointIndices, vec4 weights) {
	ivec4 info = meshInfo();
	if (info.x < 0) { return mat4(1.0); }
	// a glTF file may name joints its skin doesn't have
	ivec4 j = min(ivec4(jointIndices), ivec4(info.z - 1)) + info.x;
	return weights.x * jointAt(j.x) + weights.y * jointAt(j.y) + weights.z * jointAt(j.z) + weights.w * jointAt(j.w);
}
)glsl";

inline constexpr const char* kGlSceneFragment = R"glsl(
uniform sampler2D baseTex;
out vec4 fragColor;

vec3 shade(vec3 base, vec3 n, vec3 v, float specular) {
	vec3 l = normalize(cam.lightDir.xyz);
	float diffuse = max(dot(n, l), 0.0);
	float sky = 0.5 + 0.5 * n.y;
	vec3 h = normalize(l + v);
	float spec = pow(max(dot(n, h), 0.0), 32.0) * specular;
	return base * (0.25 + 0.2 * sky + 0.85 * diffuse) + vec3(spec);
}

vec3 rolloff(vec3 rgb) {
	float peak = max(rgb.r, max(rgb.g, rgb.b));
	if (peak > 1.0) {
		return mix(rgb / peak, vec3(1.0), 0.3 * clamp((peak - 1.0) / 2.0, 0.0, 1.0));
	}
	return rgb;
}

float eroded(float value, float erosion, float edgeIn) {
	float edge = max(edgeIn, 1e-4);
	float start = erosion * (1.0 + edge) - edge;
	return smoothstep(start, start + edge, value);
}

vec4 blendOutput(vec4 c, int mode) {
	if (mode == BLEND_PREMULTIPLIED || mode == BLEND_SCREEN) { return vec4(c.rgb * c.a, c.a); }
	if (mode == BLEND_CUTOUT) { return vec4(c.rgb, 1.0); }
	if (mode == BLEND_MULTIPLY) { return vec4(mix(vec3(1.0), c.rgb, c.a), 1.0); }
	return c;
}

float cellNoise(vec3 p) {
	vec3 c = floor(p * 14.0);
	return fract(sin(dot(c, vec3(12.9898, 78.233, 37.719))) * 43758.5453);
}
)glsl";

// ---- lines

inline constexpr const char* kGlLineVS = R"glsl(
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
out vec4 vColor;

void main() {
	vColor = aColor;
	gl_Position = cam.viewProj * vec4(aPos, 1.0);
}
)glsl";

inline constexpr const char* kGlLineFS = R"glsl(
in vec4 vColor;

void main() {
	fragColor = vColor;
}
)glsl";

// ---- meshes

inline constexpr const char* kGlMeshVS = R"glsl(
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in uvec4 aJoints;
layout(location = 4) in vec4 aWeights;
out vec3 vNormal;
out vec2 vUv;
out vec3 vWorld;

void main() {
	mat4 m = meshModel() * skinMatrix(aJoints, aWeights);
	vec4 world = m * vec4(aPos, 1.0);
	vNormal = mat3(m) * aNormal;
	vUv = aUv;
	vWorld = world.xyz;
	gl_Position = cam.viewProj * world;
}
)glsl";

/// Only the depth, for what lies in front of the liquid.
inline constexpr const char* kGlSolidFS = R"glsl(
in vec2 vUv;

void main() {
	float alpha = texture(baseTex, vUv).a * meshColor().a;
	if (meshInfo().y == BLEND_CUTOUT && alpha < kCutoutAlpha) { discard; }
	fragColor = vec4(0.0);
}
)glsl";

inline constexpr const char* kGlMeshFS = R"glsl(
in vec3 vNormal;
in vec2 vUv;
in vec3 vWorld;

void main() {
	vec4 base = texture(baseTex, vUv) * meshColor();
	ivec4 info = meshInfo();
	vec4 emissive = meshEmissive();
	if (info.y == BLEND_CUTOUT && base.a < kCutoutAlpha) { discard; }
	vec3 rgb;
	if (emissive.w > 0.5) {
		rgb = base.rgb;
	} else {
		vec3 n = normalize(vNormal);
		vec3 v = normalize(cam.camPos.xyz - vWorld);
		if (dot(n, v) < 0.0) { n = -n; }
		rgb = shade(base.rgb, n, v, 0.25);
	}
	rgb = rolloff(rgb + emissive.rgb);
	fragColor = blendOutput(vec4(rgb, base.a), info.y);
}
)glsl";

// ---- body: vsd-render's lighting, tonemap and sRGB encode (see fx_web.slang)

inline constexpr const char* kGlBodyFS = R"glsl(
in vec3 vNormal;
in vec2 vUv;
in vec3 vWorld;

const float kPi = 3.14159265;
const float kRoughness = 0.55;

vec3 fresnel(float cosTheta, vec3 f0) {
	return f0 + (1.0 - f0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

vec3 environment(vec3 d) {
	float t = clamp(d.y * 0.5 + 0.5, 0.0, 1.0);
	return mix(cam.fog.rgb * 1.5, cam.ambient.rgb, t) * cam.ambient.w;
}

vec3 srgbEncode(vec3 c) {
	vec3 lo = c * 12.92;
	vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
	return mix(hi, lo, vec3(lessThanEqual(c, vec3(0.0031308))));
}

void main() {
	vec3 albedo = (texture(baseTex, vUv) * meshColor()).rgb;
	vec3 n = normalize(vNormal);
	vec3 toEye = cam.camPos.xyz - vWorld;
	vec3 v = normalize(toEye);
	if (dot(n, v) < 0.0) { n = -n; }
	float ndotv = max(dot(n, v), 1e-4);
	vec3 f0 = vec3(0.04);

	vec3 toLight = cam.lightPos.xyz - vWorld;
	float dist = length(toLight);
	vec3 l = toLight / max(dist, 1e-4);
	vec3 h = normalize(l + v);
	float ndotl = max(dot(n, l), 0.0);
	float ndoth = max(dot(n, h), 0.0);
	float vdoth = max(dot(v, h), 0.0);
	float atten = cam.lightPos.w / (1.0 + 0.014 * dist + 0.0007 * dist * dist);

	float a = kRoughness * kRoughness;
	float a2 = a * a;
	float dd = ndoth * ndoth * (a2 - 1.0) + 1.0;
	float D = a2 / (kPi * dd * dd);
	float k = (kRoughness + 1.0) * (kRoughness + 1.0) / 8.0;
	float G = (ndotv / (ndotv * (1.0 - k) + k)) * (ndotl / (ndotl * (1.0 - k) + k));
	vec3 F = fresnel(vdoth, f0);
	vec3 specular = (D * G * F) / max(4.0 * ndotv * ndotl, 1e-4);
	vec3 kD = 1.0 - F;
	vec3 direct = (kD * albedo / kPi + specular) * cam.lightColor.rgb * atten * ndotl;

	vec3 ambient = environment(n) * albedo
		+ environment(reflect(-v, n)) * fresnel(ndotv, f0) * (1.0 - kRoughness * 0.7);
	vec3 color = ambient + direct;
	float fogAmount = 1.0 - exp(-cam.fog.w * length(toEye));
	color = mix(color, cam.fog.rgb, clamp(fogAmount, 0.0, 1.0));
	color = color / (color + vec3(1.0));
	fragColor = vec4(srgbEncode(color), 1.0);
}
)glsl";

// ---- decals: a mesh, or the ground square, drawn again and showing a texture
// projected from a box

inline constexpr const char* kGlDecalVS = R"glsl(
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 3) in uvec4 aJoints;
layout(location = 4) in vec4 aWeights;
out vec3 vNormal;
out vec3 vWorld;

// How far a decal's surface is pulled towards the camera, as a share of the
// distance: enough to win the depth test against the surface it lies on.
const float kDecalPull = 0.001;

void main() {
	mat4 m = meshModel() * skinMatrix(aJoints, aWeights);
	vec4 world = m * vec4(aPos, 1.0);
	vNormal = mat3(m) * aNormal;
	vWorld = world.xyz;
	gl_Position = cam.viewProj * vec4(mix(world.xyz, cam.camPos.xyz, kDecalPull), 1.0);
}
)glsl";

inline constexpr const char* kGlDecalFS = R"glsl(
in vec3 vNormal;
in vec3 vWorld;
uniform sampler2D reliefTex;
uniform sampler2D surfaceTex;
uniform sampler2D glowTex;
uniform vec4 decal[7];

const int DECAL_LIT = 8;
const int DECAL_RELIEF = 16;	// each: there is such a map
const int DECAL_SURFACE = 32;
const int DECAL_GLOW = 64;

vec4 decalRow(int i) { return decal[i]; }	// world -> the decal's unit box
vec4 decalColor() { return decal[3]; }
vec4 decalParams() { return decal[4]; }	// x: blend mode + DECAL_ flags, y: erosion, z: edge width, w: cos(max slope)
vec4 decalTile() { return decal[5]; }	// xy: the tile's corner, zw: its size, in texture space
vec4 decalSurface() { return decal[6]; }	// x: relief, y: depth in metres, z: roughness, w: glow

vec3 toLinear(vec3 c) { return pow(max(c, vec3(0.0)), vec3(2.2)); }
vec3 toDisplay(vec3 c) { return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2)); }

vec3 mirrored(vec3 r, float rough) {
	vec3 room = toLinear(cam.sky.rgb);
	vec3 above = room * 1.5 + vec3(0.34, 0.42, 0.52);
	vec3 below = room * 0.5 + vec3(0.015, 0.018, 0.022);
	vec3 c = mix(below, above, smoothstep(-0.25 - rough, 0.85 + rough, r.y));
	float lamp = smoothstep(0.80 - 0.5 * rough, 0.95, dot(r, normalize(cam.lightDir.xyz)));
	c += vec3(1.5, 1.45, 1.35) * lamp * (1.0 - rough);
	vec2 ceiling = r.xz / max(r.y, 0.05);
	vec2 lampAt = abs(fract(ceiling * vec2(0.62, 0.34) + vec2(0.8, 0.1)) - 0.5);
	float soft = 0.05 + 0.4 * rough;
	// 1 - smoothstep: its edges must rise here
	float lamps = (1.0 - smoothstep(0.10 - soft, 0.10 + soft, lampAt.x)) * (1.0 - smoothstep(0.36 - soft, 0.36 + soft, lampAt.y));
	return c + vec3(3.0, 3.3, 3.7) * mix(lamps, 0.25, rough) * smoothstep(0.08, 0.4, r.y) * (1.0 - rough);
}

vec3 shadeSurface(vec3 base, vec3 n, vec3 v, float occlusion, float rough, float metal, float open) {
	vec3 l = normalize(cam.lightDir.xyz);
	vec3 h = normalize(l + v);
	float nl = max(dot(n, l), 0.0) * open;
	float nv = max(dot(n, v), 1e-3);
	float sky = 0.5 + 0.5 * n.y;
	vec3 diffuse = base * (1.0 - metal) * ((0.25 + 0.2 * sky) * occlusion + 0.85 * nl);

	vec3 f0 = mix(vec3(0.04), toLinear(base), metal);
	float a = max(rough * rough, 0.012);
	float nh = max(dot(n, h), 0.0);
	float d = nh * nh * (a * a - 1.0) + 1.0;
	float k = 0.5 * a;
	float glint = a * a / (3.14159 * d * d) / (4.0 * mix(nv, 1.0, k) * mix(max(nl, 1e-3), 1.0, k));
	vec3 fh = f0 + (1.0 - f0) * pow(clamp(1.0 - dot(v, h), 0.0, 1.0), 5.0);
	vec3 fr = f0 + (max(vec3(1.0 - rough), f0) - f0) * pow(max(1.0 - nv, 0.0), 5.0);
	vec3 shine = fh * min(glint, 60.0) * nl * 2.0
		+ fr * mirrored(reflect(-v, n), rough) * occlusion * mix(1.0, 0.35, rough);
	return toDisplay(toLinear(diffuse) + shine);
}

// Half a texel of a picture, over the tile: sampling closer to the tile's border
// would mix in the next tile. A decal's picture and maps differ in size.
vec2 borderOf(sampler2D picture) {
	return 0.5 / (vec2(textureSize(picture, 0)) * decalTile().zw);
}

vec2 inTile(vec2 uv, vec2 border) {
	vec4 tile = decalTile();
	return tile.xy + clamp(uv, border, 1.0 - border) * tile.zw;
}

float reliefDepth(vec2 uv, vec2 border) {
	return 1.0 - textureLod(reliefTex, inTile(uv, border), 0.0).a;
}

vec2 slide(vec3 dir, vec3 n) {
	vec3 along = (dir - n * dot(dir, n)) / max(abs(dot(dir, n)), 0.2);
	return vec2(dot(decalRow(0).xyz, along), dot(decalRow(2).xyz, along));
}

void main() {
	vec4 row0 = decalRow(0);
	vec4 row1 = decalRow(1);
	vec4 row2 = decalRow(2);
	vec4 params = decalParams();
	vec4 shape = decalSurface();
	vec4 world = vec4(vWorld, 1.0);
	vec3 p = vec3(dot(row0, world), dot(row1, world), dot(row2, world));
	if (any(greaterThan(abs(p), vec3(0.5)))) { discard; }
	int bits = int(params.x + 0.5);
	int mode = bits & 7;
	bool lit = (bits & DECAL_LIT) != 0;
	bool hasRelief = (bits & DECAL_RELIEF) != 0;
	bool hasSurface = (bits & DECAL_SURFACE) != 0;
	bool glows = (bits & DECAL_GLOW) != 0;

	vec3 n = normalize(vNormal);
	vec3 v = normalize(cam.camPos.xyz - vWorld);
	if (dot(n, v) < 0.0) { n = -n; }
	// Surfaces turned too far from the projector would only get a smear, and
	// the box's top and bottom end softly.
	float facing = dot(n, normalize(row1.xyz));
	float fade = smoothstep(params.w - 0.1, params.w, facing) * (1.0 - smoothstep(0.4, 0.5, abs(p.y)));

	vec2 reliefBorder = borderOf(reliefTex);
	vec2 uv = p.xz + 0.5;	// the texture's top is -Z

	// Depth: follow the view ray down into the relief to where it lands, then
	// look from there to the light.
	float open = 1.0;
	if (hasRelief && shape.y > 0.0) {
		vec2 whole = slide(-v, n) * shape.y;	// over the tile, from top to bottom
		int steps = int(mix(40.0, 14.0, clamp(dot(n, v), 0.0, 1.0)));
		float stride = 1.0 / float(steps);
		float at = 0.0;
		for (int s = 0; s < steps; ++s) {
			if (reliefDepth(uv + whole * at, reliefBorder) <= at) { break; }
			at += stride;
		}
		// it went under within the last step: halve that down
		float above = max(at - stride, 0.0);
		for (int s = 0; s < 5; ++s) {
			float mid = 0.5 * (above + at);
			if (reliefDepth(uv + whole * mid, reliefBorder) > mid) { above = mid; } else { at = mid; }
		}
		uv += whole * at;
		// The view left the tile under the surface: the decal ends here, or its
		// border would be drawn out.
		if (any(greaterThan(abs(uv - 0.5), vec2(0.5)))) { discard; }
		if (lit) {
			vec2 up = slide(normalize(cam.lightDir.xyz), n) * shape.y;
			float block = 0.0;
			for (int s = 1; s <= 10; ++s) {
				float rise = at * float(s) / 10.0;
				float gap = (at - rise) - reliefDepth(uv + up * rise, reliefBorder);
				block = max(block, gap / (0.15 + rise));
			}
			open = 1.0 - clamp(block * 2.5, 0.0, 1.0);
		}
	}

	vec4 t = textureLod(baseTex, inTile(uv, borderOf(baseTex)), 0.0);
	vec4 surface = vec4(1.0, 1.0, 0.0, 1.0);
	if (hasSurface) { surface = textureLod(surfaceTex, inTile(uv, borderOf(surfaceTex)), 0.0); }
	float left = eroded(t.a * surface.a, params.y, params.z);
	t.a *= left;
	vec4 c = t * decalColor();
	float rough = surface.g * shape.z;
	if (lit) {
		if (hasRelief || hasSurface || rough < 1.0) {
			vec3 bent = n;
			if (hasRelief) {
				vec3 m = textureLod(reliefTex, inTile(uv, reliefBorder), 0.0).rgb * (255.0 / 127.0) - 128.0 / 127.0;
				vec3 right = row0.xyz - n * dot(row0.xyz, n);
				vec3 top = n * dot(row2.xyz, n) - row2.xyz;
				bent = normalize(right / max(length(right), 1e-6) * m.x * shape.x
					+ top / max(length(top), 1e-6) * m.y * shape.x + n * max(m.z, 0.05));
			}
			c = vec4(shadeSurface(c.rgb, bent, v, surface.r, rough, surface.b, open), c.a);
		} else {
			c = vec4(shade(c.rgb, n, v, 0.0), c.a);
		}
	}
	vec3 glow = vec3(0.0);
	if (glows) { glow = textureLod(glowTex, inTile(uv, borderOf(glowTex)), 0.0).rgb * shape.w; }
	c.a *= fade;
	// Over paint the glow adds light of its own, where the picture is clear
	// too. The other modes have one colour, and it joins that.
	if (glows && mode == BLEND_PREMULTIPLIED) {
		glow *= decalColor().a * fade * left;
		if (max(c.a, max(glow.r, max(glow.g, glow.b))) <= 0.002) { discard; }
		fragColor = vec4(rolloff(rolloff(c.rgb) * c.a + glow), c.a);
		return;
	}
	c = vec4(rolloff(c.rgb + glow), c.a);
	if (mode == BLEND_CUTOUT ? c.a < kCutoutAlpha : c.a <= 0.002) { discard; }
	fragColor = blendOutput(c, mode);
}
)glsl";

// ---- sprites

inline constexpr const char* kGlParticleVS = R"glsl(
layout(location = 0) in vec4 iPosSize;
layout(location = 1) in vec4 iColor;
layout(location = 2) in vec4 iVelRot;
layout(location = 3) in vec4 iExtra;
out vec2 vUv;
out vec4 vColor;
out vec4 vTile;
out float vErosion;
out vec3 vRight;
out vec3 vUp;
out vec3 vWorld;

const vec2 corners[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));

void main() {
	vec2 c = corners[gl_VertexID];
	vec4 atlas = batchAtlas();
	vec4 up4 = batchUp();
	vec4 params = batchParams();
	vUv = vec2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);
	vColor = iColor * batchTint();
	vErosion = iExtra.y;
	vec2 tiles = max(atlas.xy, vec2(1.0));
	float tile = floor(iExtra.x + 0.5);
	vTile = vec4(vec2(tile - tiles.x * floor(tile / tiles.x), floor(tile / tiles.x)) / tiles, 1.0 / tiles);

	vec3 pos = iPosSize.xyz;
	float size = iPosSize.w * 0.5;
	vec3 vel = iVelRot.xyz;
	int orient = int(params.z + 0.5);
	vec3 viewDir = normalize(pos - cam.camPos.xyz);

	vec3 right = cam.camRight.xyz * size;
	vec3 up = cam.camUp.xyz * size;
	float spin = 0.0;
	if (orient == ORIENT_VELOCITY) {
		vec3 along = vel - dot(vel, viewDir) * viewDir;
		float speed = length(along);
		if (speed > 1e-4) {
			vec3 axis = along / speed;
			right = normalize(cross(axis, viewDir)) * size;
			up = axis * size * (1.0 + params.x * length(vel));
		} else {
			spin = iVelRot.w;
		}
	} else if (orient == ORIENT_HORIZONTAL) {
		vec3 n = up4.xyz;
		vec4 q = vec4(1.0, 0.0, 0.0, 0.0);
		if (n.y >= -0.9999) { q = normalize(vec4(n.z, 0.0, -n.x, 1.0 + n.y)); }
		right = rotateQ(q, vec3(0.0, 0.0, 1.0)) * size;
		up = rotateQ(q, vec3(1.0, 0.0, 0.0)) * size;
		spin = iVelRot.w;
	} else if (orient == ORIENT_VERTICAL) {
		vec3 axis = up4.xyz;
		vec3 side = cross(axis, viewDir);
		float len = length(side);
		if (len > 1e-4) { right = side / len * size; } else { right = cam.camRight.xyz * size; }
		up = axis * size;
	} else {
		spin = iVelRot.w;
	}
	if (spin != 0.0) {
		float a = radians(spin);
		float s = sin(a);
		float co = cos(a);
		vec3 r0 = right;
		right = r0 * co + up * s;
		up = up * co - r0 * s;
	}
	pos += right * c.x + up * c.y;
	vRight = right;
	vUp = up;
	vWorld = pos;
	gl_Position = cam.viewProj * vec4(pos, 1.0);
}
)glsl";

inline constexpr const char* kGlParticleFS = R"glsl(
in vec2 vUv;
in vec4 vColor;
in vec4 vTile;
in float vErosion;
in vec3 vRight;
in vec3 vUp;
in vec3 vWorld;

void main() {
	vec4 atlas = batchAtlas();
	vec4 params = batchParams();
	vec2 dims = vec2(textureSize(baseTex, 0));
	vec2 inset = 0.5 / (dims * vTile.zw);
	vec2 uv = atlas.x * atlas.y > 1.5 ? clamp(vUv, inset, 1.0 - inset) : vUv;
	vec4 t = texture(baseTex, vTile.xy + uv * vTile.zw);
	int mode = int(params.y + 0.5);
	int shading = int(params.w + 0.5);
	float textureAlpha = t.a;
	float erosion = eroded(t.a, vErosion, atlas.z);
	t.a *= erosion;
	vec4 c = t * vColor;

	if (shading != SHADING_UNLIT) {
		vec2 p = vec2(vUv.x, 1.0 - vUv.y) * 2.0 - 1.0;
		float z = sqrt(max(1.0 - dot(p, p), 0.0));
		vec3 v = normalize(cam.camPos.xyz - vWorld);
		vec3 right = normalize(vRight);
		vec3 up = normalize(vUp);
		vec3 face = normalize(cross(right, up));
		if (dot(face, v) < 0.0) { face = -face; }
		vec3 n = normalize(right * p.x + up * p.y + face * z);
		if (shading == SHADING_LIT) {
			c = vec4(shade(c.rgb, n, v, 0.0) + c.rgb * batchUp().w, c.a);
		} else {
			float rim = pow(1.0 - max(dot(n, v), 0.0), 1.2);
			float ball = 1.0 - smoothstep(0.94, 1.0, length(p));
			c = vec4(c.rgb * (1.0 + batchUp().w), vColor.a * erosion * ball * mix(0.12 * textureAlpha, 1.0, rim));
		}
	}
	if (mode == BLEND_CUTOUT ? c.a < kCutoutAlpha : c.a <= 0.002) { discard; }
	fragColor = blendOutput(c, mode);
}
)glsl";

// ---- mesh particles

inline constexpr const char* kGlParticleMeshVS = R"glsl(
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec4 iPosSize;
layout(location = 4) in vec4 iColor;
layout(location = 5) in vec4 iRotation;
layout(location = 6) in vec4 iExtra;
out vec3 vNormal;
out vec2 vUv;
out vec3 vWorld;
out vec4 vColor;
out vec4 vLocal;

void main() {
	// The node's rows: v * M with rows as columns is the rows times v.
	mat3 rows = mat3(pc[5].xyz, pc[6].xyz, pc[7].xyz);
	vec3 offset = vec3(pc[5].w, pc[6].w, pc[7].w);
	vec3 local = aPos * rows + offset;
	vec3 world = iPosSize.xyz + rotateQ(iRotation, local * iPosSize.w);
	vNormal = rotateQ(iRotation, aNormal * rows);
	vUv = aUv;
	vWorld = world;
	vColor = iColor * batchTint() * batchBase();
	vLocal = vec4(local + iExtra.z * 7.0, iExtra.y);
	gl_Position = cam.viewProj * vec4(world, 1.0);
}
)glsl";

inline constexpr const char* kGlParticleMeshFS = R"glsl(
in vec3 vNormal;
in vec2 vUv;
in vec3 vWorld;
in vec4 vColor;
in vec4 vLocal;

void main() {
	vec4 c = texture(baseTex, vUv) * vColor;
	vec4 params = batchParams();
	int mode = int(params.y + 0.5);
	int shading = int(params.w + 0.5);
	if (vLocal.w > 0.0) {
		if (eroded(cellNoise(vLocal.xyz), vLocal.w, batchAtlas().z) < 0.5) { discard; }
	}
	if (shading != SHADING_UNLIT) {
		vec3 n = normalize(vNormal);
		vec3 v = normalize(cam.camPos.xyz - vWorld);
		if (dot(n, v) < 0.0) { n = -n; }
		if (shading == SHADING_LIT) {
			c = vec4(shade(c.rgb, n, v, 0.25) + c.rgb * batchUp().w, c.a);
		} else {
			float rim = pow(1.0 - max(dot(n, v), 0.0), 1.5);
			c = vec4(c.rgb * (1.0 + batchUp().w), c.a * (0.12 + 0.88 * rim));
		}
	}
	c = vec4(rolloff(c.rgb), c.a);
	if (mode == BLEND_CUTOUT ? c.a < kCutoutAlpha : c.a <= 0.002) { discard; }
	fragColor = blendOutput(c, mode);
}
)glsl";

} // namespace fx::web
