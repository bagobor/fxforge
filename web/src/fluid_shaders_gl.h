#pragma once

// GLSL ES 3.00 for GlFluidRenderer: the WGSL in fluid_shaders.h, function for
// function. Change both together, with fxforge's src/render/shaders/fluid.slang.
//
// GL counts rows from the bottom, and so does everything here: the uniforms
// come with a projection that has y up, and nothing is turned over. Clip space
// depth runs from -1, the depth buffer and gl_FragDepth from 0 as elsewhere.
//
// Each program is kGlFluidCommon, then the stage's own code.

namespace fx::web {

inline constexpr const char* kGlFluidCommon = R"glsl(#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;

layout(std140) uniform FluidFrame {
	mat4 view;
	vec4 proj;	// x, y: scale to clip space; z, w: distance to depth
	vec4 size;	// of the targets in pixels, and one over it
	vec4 light;	// xyz: towards the light, in the world
	vec4 sky;	// rgb: the colour behind the effect
	vec4 tiles;	// x, y: how many across and up; z: pixels along a side
	vec4 backdropRect;	// where the scene is in the backdrop texture: corner, size
} frame;

uniform vec4 pcTint;	// of the track; the blurs: x, y the direction in pixels, z: width in ball radii, w: 1 for the second direction
uniform vec4 pcBall;	// x: ball radius over sprite size, y: stretch, z: emissive; smooth: x 1 to close the cracks

float saturate(float x) { return clamp(x, 0.0, 1.0); }

vec2 corner(int i) {
	vec2 corners[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
	return corners[i];
}

const vec4 kOutside = vec4(0.0, 0.0, -2.0, 1.0);
)glsl";

// ---- the balls

inline constexpr const char* kGlBallCommon = R"glsl(
layout(location = 0) in vec4 aPosSize;
layout(location = 1) in vec4 aColor;
layout(location = 2) in vec4 aVelRot;
layout(location = 3) in vec4 aExtra;	// y: erosion

struct Placed {
	vec3 centre;
	float r;
	vec2 across;	// half its sides
	vec2 along;
	float alpha;
	float presence;
};

Placed place() {
	Placed b;
	b.centre = (frame.view * vec4(aPosSize.xyz, 1.0)).xyz;
	vec3 vel = (frame.view * vec4(aVelRot.xyz, 0.0)).xyz;
	b.r = aPosSize.w * pcBall.x;
	// a fast ball is drawn out along its way, as the sprites are
	float speed = length(vel.xy);
	vec2 along = speed > 1e-4 ? vel.xy / speed : vec2(0.0, 1.0);
	b.across = vec2(along.y, -along.x) * b.r;
	b.along = along * (b.r * (1.0 + pcBall.y * speed));
	b.alpha = aColor.a * (1.0 - aExtra.y);
	b.presence = smoothstep(0.0, 0.1, b.alpha) * pcTint.a;
	return b;
}

bool dead(Placed b) { return b.r <= 0.0 || b.presence <= 0.0; }

// GL's depth in clip space, from the distance
float clipDepth(float d) { return 2.0 * (frame.proj.w - frame.proj.z * d) - d; }
)glsl";

inline constexpr const char* kGlBallVS = R"glsl(
out vec2 vAt;	// -1..1 across the ball
flat out vec4 vColor;
flat out vec4 vLook;	// x: distance of the centre, y: radius, z: presence

void main() {
	vec2 c = corner(gl_VertexID);
	Placed b = place();
	vAt = c;
	vColor = vec4(aColor.rgb * pcTint.rgb, b.alpha);
	vLook = vec4(-b.centre.z, b.r, b.presence, 0.0);
	vec2 p = b.centre.xy + b.across * c.x + b.along * c.y;
	float d = -b.centre.z;
	gl_Position = dead(b) ? kOutside : vec4(p * frame.proj.xy, clipDepth(d), d);
}
)glsl";

// Every tile the ball's square touches: the box around it, and half a tile
// more on each side, so that it holds the middle of all of them.
inline constexpr const char* kGlTileVS = R"glsl(
void main() {
	Placed b = place();
	float d = -b.centre.z;
	gl_Position = kOutside;
	if (dead(b) || d <= 0.0) { return; }
	vec2 c = corner(gl_VertexID);
	vec2 side = (abs(b.across) + abs(b.along)) * abs(frame.proj.xy);
	vec2 ndc = clamp((b.centre.xy * frame.proj.xy + side * c) / d, vec2(-2.0), vec2(2.0));
	vec2 tile = (ndc * 0.5 + 0.5) * frame.size.xy / frame.tiles.z + c * 0.51;
	gl_Position = vec4(tile / frame.tiles.xy * 2.0 - 1.0, clipDepth(d) / d, 1.0);
}
)glsl";

inline constexpr const char* kGlTileFS = R"glsl(
out vec4 fragColor;
void main() { fragColor = vec4(1.0); }
)glsl";

inline constexpr const char* kGlThicknessFS = R"glsl(
in vec2 vAt;
flat in vec4 vColor;
flat in vec4 vLook;
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outLook;

void main() {
	float d2 = dot(vAt, vAt);
	if (d2 >= 1.0) { discard; }
	float through = 1.0 - d2;	// a ball's is the root of this; without its steep edge the sum is smooth
	outColor = vec4(vColor.rgb, 1.0) * through;
	outLook = vec4(vColor.a, pcBall.z, vLook.z, 0.0) * through;
}
)glsl";

inline constexpr const char* kGlDepthFS = R"glsl(
in vec2 vAt;
flat in vec4 vColor;
flat in vec4 vLook;
layout(location = 0) out vec4 outDepth;

void main() {
	float d2 = dot(vAt, vAt);
	if (d2 >= 1.0 || vLook.z < 0.05) { discard; }
	float d = vLook.x - vLook.y * sqrt(max(1.0 - d2, 0.0));
	outDepth = vec4(d, vLook.y, 0.0, 0.0);
	gl_FragDepth = saturate(frame.proj.w / max(d, 1e-4) - frame.proj.z);
}
)glsl";

// ---- over the rows with liquid

inline constexpr const char* kGlScreenVS = R"glsl(
uniform sampler2D tileMap;	// a texel for each tile: 1 where a ball touches it
out vec2 vUv;

void main() {
	int row = gl_VertexID / 6;
	int end = int(frame.tiles.x);
	vec2 c = corner(gl_VertexID % 6);
	int x = c.x < 0.0 ? 0 : end - 1;
	int way = c.x < 0.0 ? 1 : -1;
	while (x >= 0 && x < end) {
		if (texelFetch(tileMap, ivec2(x, row), 0).x >= 0.5) { break; }
		x += way;
	}
	// the last tiles reach past the picture
	vUv = min((vec2(float(x), float(row)) + c * 0.5 + 0.5) * frame.tiles.z, frame.size.xy) * frame.size.zw;
	gl_Position = x >= 0 && x < end ? vec4(vUv * 2.0 - 1.0, 0.0, 1.0) : kOutside;
}
)glsl";

inline constexpr const char* kGlScreenFragment = R"glsl(
uniform sampler2D depthMap;	// r: distance along the view, 0 for none; g: ball radius
in vec2 vUv;

bool offPicture(ivec2 p) { return any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, ivec2(frame.size.xy))); }

vec2 depthAt(ivec2 p) {
	if (offPicture(p)) { return vec2(0.0); }
	return texelFetch(depthMap, p, 0).xy;
}
)glsl";

inline constexpr const char* kGlSmoothFS = R"glsl(
layout(location = 0) out vec4 outDepth;

const int kTaps = 20;			// on either side
const float kMaxPixels = 60.0;	// the widest blur

// The wide blurs stop at every edge, and where two bodies melt into one that
// leaves cracks a pixel or two wide: this closes them.
vec2 closeCracks(ivec2 p, vec2 here) {
	float range = max(here.y * 2.5, 1e-4);
	float sum = here.x;
	float weight = 1.0;
	for (int y = -2; y <= 2; y++) {
		for (int x = -2; x <= 2; x++) {
			float d = depthAt(p + ivec2(x, y)).x;
			if ((x == 0 && y == 0) || d <= 0.0 || depthAt(p - ivec2(x, y)).x <= 0.0 || abs(d - here.x) > range) { continue; }
			float w = exp(-0.25 * float(x * x + y * y));
			sum += d * w;
			weight += w;
		}
	}
	return vec2(sum / weight, here.y);
}

// One direction of a blur that keeps to the body of liquid it starts on.
vec2 smoothed() {
	ivec2 p = ivec2(vUv * frame.size.xy);
	vec2 here = depthAt(p);
	if (here.x <= 0.0) { return vec2(0.0); }
	if (pcBall.x > 0.5) { return closeCracks(p, here); }
	float sigma = here.y * pcTint.z;
	float pixels = min(sigma * abs(frame.proj.y) * 0.5 * frame.size.y / here.x, kMaxPixels * 0.5);
	pixels = max(pixels, 1.2);	// or the steps of the taps before stay
	float reach = pixels * 2.0;
	float stride = max(reach / float(kTaps), 1.0);
	float range = max(here.y * 5.0, 1e-4);
	float sum = here.x;
	float weight = 1.0;
	vec2 dir = pcTint.xy;
	for (int k = 1; k <= kTaps; k++) {
		float at = floor(float(k) * stride + 0.5);
		if (at > reach + 0.5) { break; }
		float w = exp(-0.5 * at * at / (pixels * pixels));
		float a = depthAt(p + ivec2(dir * at)).x;
		float b = depthAt(p - ivec2(dir * at)).x;
		// Both sides or neither: one alone would tilt the surface at its edge.
		if (a <= 0.0 || b <= 0.0 || a < here.x - range || b < here.x - range) { continue; }
		sum += (min(a, here.x + range) + min(b, here.x + range)) * w;
		weight += 2.0 * w;
	}
	return vec2(sum / weight, here.y);
}

void main() { outDepth = vec4(smoothed(), 0.0, 0.0); }
)glsl";

// One direction of a plain blur of both sums. Pixels a solid hides don't count.
inline constexpr const char* kGlSoftenFS = R"glsl(
uniform sampler2D colorSum;	// rgb: colour, a: thickness, in balls
uniform sampler2D lookSum;	// x: alpha, y: emissive, z: presence, each times the thickness; w: once softened, the share of liquid around
uniform sampler2D nearest;	// the depth buffer: solids, and the liquid's front
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 outLook;

void main() {
	ivec2 p = ivec2(vUv * frame.size.xy);
	outColor = texelFetch(colorSum, p, 0);
	outLook = texelFetch(lookSum, p, 0);
	vec2 here = depthAt(p);
	if (here.x <= 0.0 || outColor.a <= 1e-3) { return; }
	bool second = pcTint.w > 0.5;
	if (!second) { outLook.w = 1.0; }
	float pixels = min(here.y * pcTint.z * abs(frame.proj.y) * 0.5 * frame.size.y / here.x, 24.0);
	ivec2 dir = ivec2(pcTint.xy);
	const int count = 8;
	float stride = max(pixels * 2.0 / float(count), 1.0);
	float weight = 1.0;
	for (int k = -count; k <= count; k++) {
		if (k == 0) { continue; }
		int at = int(floor(float(k) * stride + 0.5));
		ivec2 q = p + dir * at;
		if (offPicture(q)) { continue; }
		vec4 c = texelFetch(colorSum, q, 0);
		if (c.a <= 0.0) {
			float solid = frame.proj.w / max(texelFetch(nearest, q, 0).x + frame.proj.z, 1e-6);
			if (solid < here.x) { continue; }
		}
		float w = exp(-0.5 * float(at * at) / (pixels * pixels));
		outColor += c * w;
		vec4 l = texelFetch(lookSum, q, 0);
		if (!second) { l.w = c.a > 0.0 ? 1.0 : 0.0; }
		outLook += l * w;
		weight += w;
	}
	outColor /= weight;
	outLook /= weight;
}
)glsl";

inline constexpr const char* kGlSurfaceFS = R"glsl(
uniform sampler2D colorSum;
uniform sampler2D lookSum;
uniform sampler2D backdrop;	// the picture behind the liquid
layout(location = 0) out vec4 fragColor;

vec3 viewAt(ivec2 p, float d) {
	vec2 ndc = (vec2(p) + 0.5) * frame.size.zw * 2.0 - 1.0;
	return vec3(ndc / frame.proj.xy, -1.0) * d;
}

// The step to a neighbour, on the side where the surface goes on.
vec3 slope(ivec2 p, vec3 here, ivec2 way, float range) {
	float a = depthAt(p + way).x;
	float b = depthAt(p - way).x;
	bool hasA = a > 0.0 && abs(a + here.z) < range;
	bool hasB = b > 0.0 && abs(b + here.z) < range;
	if (hasA && hasB) { return viewAt(p + way, a) - viewAt(p - way, b); }
	if (hasA) { return viewAt(p + way, a) - here; }
	if (hasB) { return here - viewAt(p - way, b); }
	return viewAt(p + way, -here.z) - here;
}

vec3 toLinear(vec3 c) { return pow(max(c, vec3(0.0)), vec3(2.2)); }
vec3 toDisplay(vec3 c) { return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2)); }

// What the liquid mirrors: a dim room, lighter above, with a wide soft lamp
// where the light comes from.
vec3 mirrored(vec3 r) {
	vec3 room = toLinear(frame.sky.rgb);
	vec3 above = room * 1.5 + vec3(0.34, 0.42, 0.52);
	vec3 below = room * 0.5 + vec3(0.015, 0.018, 0.022);
	vec3 c = mix(below, above, smoothstep(-0.25, 0.85, r.y));
	float lamp = smoothstep(0.80, 0.95, dot(r, frame.light.xyz));
	return c + vec3(1.5, 1.45, 1.35) * lamp;
}

void main() {
	ivec2 p = ivec2(vUv * frame.size.xy);
	vec2 here = depthAt(p);
	vec4 color = texelFetch(colorSum, p, 0);
	vec4 look = texelFetch(lookSum, p, 0);
	// The outline runs where liquid is two thirds of what is around: a
	// little inside the balls, which are drawn as much too large.
	float inside = saturate((look.w - 0.64) / max(fwidth(look.w), 1e-3) + 0.5);
	if (here.x <= 0.0 || color.a <= 1e-3 || inside <= 0.0) { discard; }
	look /= max(color.a, 1e-3);
	float thick = color.a;
	float radius = max(here.y, 1e-5);

	vec3 at = viewAt(p, here.x);
	float range = radius * 4.0;
	vec3 n = normalize(cross(slope(p, at, ivec2(1, 0), range), slope(p, at, ivec2(0, 1), range)));
	if (n.z < 0.0) { n = -n; }
	vec3 v = normalize(-at);
	// to the world, where the light and the room are: the inverse of a turn
	// is its transpose, and v * M is transpose(M) * v
	mat3 turn = mat3(frame.view);
	vec3 worldN = n * turn;
	vec3 worldV = v * turn;
	vec3 l = frame.light.xyz;

	vec3 base = toLinear(color.rgb / max(color.a, 1e-3));
	// As many layers of its colour as there are balls: alpha 1 is paint or
	// lava, a low one clear water.
	float murk = 1.0 - pow(1.0 - min(look.x, 0.995), thick * 0.3);
	vec3 tint = exp(-(1.0 - base) * thick * 0.18);

	float diffuse = saturate(dot(worldN, l) * 0.75 + 0.25);
	vec3 body = base * (0.30 + 0.25 * (0.5 + 0.5 * worldN.y) + 0.95 * diffuse) + base * look.y;

	float fresnel = 0.04 + 0.96 * pow(1.0 - saturate(dot(n, v)), 4.0);
	vec3 mirror = mirrored(reflect(-worldV, worldN));
	float shine = pow(saturate(dot(worldN, normalize(l + worldV))), 240.0) * 2.5;

	// Bent by the surface: what is seen moves against its slope, further
	// through deep liquid.
	float bend = radius * min(thick, 5.0) * 0.9 * frame.proj.x * 0.5 / max(here.x, 1e-4);
	vec2 uv = vUv - vec2(n.x, n.y * frame.size.x * frame.size.w) * bend;
	// something in front of the liquid is not behind it
	if (depthAt(ivec2(uv * frame.size.xy)).x <= 0.0) { uv = vUv; }
	// half a pixel inside the scene's part: the editor's panels are around it
	uv = clamp(uv, frame.size.zw * 0.5, 1.0 - frame.size.zw * 0.5);
	vec3 behind = toLinear(textureLod(backdrop, frame.backdropRect.xy + uv * frame.backdropRect.zw, 0.0).rgb) * tint;
	vec3 c = mix(mix(behind, body, murk), mirror, fresnel) + shine;
	float edge = inside * saturate(look.z);
	fragColor = vec4(toDisplay(c) * edge, edge);
	// Smoothing may push the surface a little into what it lies on.
	float front = max(here.x - radius, 1e-4);
	gl_FragDepth = saturate(frame.proj.w / front - frame.proj.z);
}
)glsl";

} // namespace fx::web
