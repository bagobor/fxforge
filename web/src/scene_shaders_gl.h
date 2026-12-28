#pragma once

// GLSL ES 3.00 for GlSceneRenderer: the WGSL in scene_shaders.h, line for
// line. Change both together. WebGL 2 has no storage buffers and no push
// constants, so the joints come from a float texture (four texels a matrix,
// 256 matrices a row) and the push block is a uniform vec4 array, with the
// mesh push's integer row in its own ivec4.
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

// ---- body: vsd-render's lighting, tonemap and sRGB encode (see scene_shaders.h)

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
