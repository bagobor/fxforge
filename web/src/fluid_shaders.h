#pragma once

// WGSL for FluidRenderer: fxforge's fluid.slang ported by hand, function for
// function. Keep it in step with fxforge's src/render/shaders/fluid.slang,
// which says what each step is for, and with fluid_shaders_gl.h.
//
// The maths is in Vulkan's clip space, y down, as native: the vertex shaders
// turn y over at the very end, and rows count from the top either way.

namespace fx::web {

inline constexpr const char* kFluidWgsl = R"wgsl(
struct FluidFrame {
	view: mat4x4f,
	proj: vec4f,	// x, y: scale to clip space; z, w: distance to depth
	size: vec4f,	// of the targets in pixels, and one over it
	light: vec4f,	// xyz: towards the light, in the world
	sky: vec4f,		// rgb: the colour behind the effect
	tiles: vec4f,	// x, y: how many across and down; z: pixels along a side
	backdrop: vec4f,	// where the scene is in the backdrop texture: corner, size
};
struct FluidPush {
	tint: vec4f,	// of the track; the blurs: x, y the direction in pixels, z: width in ball radii, w: 1 for the second direction
	ball: vec4f,	// x: ball radius over sprite size, y: stretch, z: emissive; smooth: x 1 to close the cracks
};
@group(0) @binding(0) var<uniform> frame: FluidFrame;
@group(0) @binding(1) var<uniform> pc: FluidPush;

@group(1) @binding(0) var depthMap: texture_2d<f32>;	// r: distance along the view, 0 for none; g: ball radius
@group(1) @binding(1) var colorSum: texture_2d<f32>;	// rgb: colour, a: thickness, in balls
@group(1) @binding(2) var lookSum: texture_2d<f32>;		// x: alpha, y: emissive, z: presence, each times the thickness; w: once softened, the share of liquid around
@group(1) @binding(3) var nearest: texture_depth_2d;	// the depth buffer: solids, and the liquid's front
@group(1) @binding(4) var tileMap: texture_2d<f32>;		// a texel for each tile: 1 where a ball touches it

@group(2) @binding(0) var backdrop: texture_2d<f32>;	// the picture behind the liquid
@group(2) @binding(1) var backdropSampler: sampler;

// ---- the balls

struct BallIn {
	@builtin(vertex_index) vertex: u32,
	@location(0) posSize: vec4f,
	@location(1) color: vec4f,
	@location(2) velRot: vec4f,
	@location(3) extra: vec4f,	// y: erosion
};
struct BallOut {
	@builtin(position) pos: vec4f,
	@location(0) at: vec2f,		// -1..1 across the ball
	@location(1) @interpolate(flat) color: vec4f,
	@location(2) @interpolate(flat) look: vec4f,	// x: distance of the centre, y: radius, z: presence
};

fn corner(i: u32) -> vec2f {
	var corners = array<vec2f, 6>(vec2f(-1.0, -1.0), vec2f(1.0, -1.0), vec2f(1.0, 1.0), vec2f(-1.0, -1.0), vec2f(1.0, 1.0), vec2f(-1.0, 1.0));
	return corners[i];
}

struct Placed {
	centre: vec3f,
	r: f32,
	across: vec2f,	// half its sides
	along: vec2f,
	alpha: f32,
	presence: f32,
};

fn place(i: BallIn) -> Placed {
	var b: Placed;
	b.centre = (frame.view * vec4f(i.posSize.xyz, 1.0)).xyz;
	let vel = (frame.view * vec4f(i.velRot.xyz, 0.0)).xyz;
	b.r = i.posSize.w * pc.ball.x;
	// a fast ball is drawn out along its way, as the sprites are
	let speed = length(vel.xy);
	var along = vec2f(0.0, 1.0);
	if (speed > 1e-4) { along = vel.xy / speed; }
	b.across = vec2f(along.y, -along.x) * b.r;
	b.along = along * (b.r * (1.0 + pc.ball.y * speed));
	b.alpha = i.color.a * (1.0 - i.extra.y);
	b.presence = smoothstep(0.0, 0.1, b.alpha) * pc.tint.a;
	return b;
}

fn dead(b: Placed) -> bool { return b.r <= 0.0 || b.presence <= 0.0; }

const outside = vec4f(0.0, 0.0, -1.0, 1.0);

@vertex fn ballVS(i: BallIn) -> BallOut {
	let c = corner(i.vertex);
	let b = place(i);
	var o: BallOut;
	o.at = c;
	o.color = vec4f(i.color.rgb * pc.tint.rgb, b.alpha);
	o.look = vec4f(-b.centre.z, b.r, b.presence, 0.0);
	let p = b.centre.xy + b.across * c.x + b.along * c.y;
	let d = -b.centre.z;
	o.pos = outside;
	if (!dead(b)) { o.pos = vec4f(p * frame.proj.xy * vec2f(1.0, -1.0), frame.proj.w - frame.proj.z * d, d); }
	return o;
}

// Every tile the ball's square touches: the box around it, and half a tile
// more on each side, so that it holds the middle of all of them.
@vertex fn tileVS(i: BallIn) -> @builtin(position) vec4f {
	let b = place(i);
	let d = -b.centre.z;
	if (dead(b) || d <= 0.0) { return outside; }
	let c = corner(i.vertex);
	let side = (abs(b.across) + abs(b.along)) * abs(frame.proj.xy);
	let ndc = clamp((b.centre.xy * frame.proj.xy + side * c) / d, vec2f(-2.0), vec2f(2.0));
	let tile = (ndc * 0.5 + 0.5) * frame.size.xy / frame.tiles.z + c * 0.51;
	let at = tile / frame.tiles.xy * 2.0 - 1.0;
	return vec4f(at.x, -at.y, (frame.proj.w - frame.proj.z * d) / d, 1.0);
}

@fragment fn tileFS() -> @location(0) vec4f { return vec4f(1.0); }

struct SumsOut {
	@location(0) color: vec4f,
	@location(1) look: vec4f,
};

@fragment fn thicknessFS(i: BallOut) -> SumsOut {
	let d2 = dot(i.at, i.at);
	if (d2 >= 1.0) { discard; }
	let through = 1.0 - d2;	// a ball's is the root of this; without its steep edge the sum is smooth
	var o: SumsOut;
	o.color = vec4f(i.color.rgb, 1.0) * through;
	o.look = vec4f(i.color.a, pc.ball.z, i.look.z, 0.0) * through;
	return o;
}

struct DepthOut {
	@location(0) depth: vec2f,
	@builtin(frag_depth) z: f32,
};

@fragment fn depthFS(i: BallOut) -> DepthOut {
	let d2 = dot(i.at, i.at);
	if (d2 >= 1.0 || i.look.z < 0.05) { discard; }
	let d = i.look.x - i.look.y * sqrt(max(1.0 - d2, 0.0));
	var o: DepthOut;
	o.depth = vec2f(d, i.look.y);
	o.z = saturate(frame.proj.w / max(d, 1e-4) - frame.proj.z);
	return o;
}

// ---- over the rows with liquid

struct ScreenOut {
	@builtin(position) pos: vec4f,
	@location(0) uv: vec2f,
};

@vertex fn screenVS(@builtin(vertex_index) vertex: u32) -> ScreenOut {
	let row = i32(vertex / 6u);
	let end = i32(frame.tiles.x);
	let c = corner(vertex % 6u);
	var x = select(end - 1, 0, c.x < 0.0);
	let way = select(-1, 1, c.x < 0.0);
	while (x >= 0 && x < end) {
		if (textureLoad(tileMap, vec2i(x, row), 0).x >= 0.5) { break; }
		x += way;
	}
	var o: ScreenOut;
	// the last tiles reach past the picture
	o.uv = min((vec2f(f32(x), f32(row)) + c * 0.5 + 0.5) * frame.tiles.z, frame.size.xy) * frame.size.zw;
	o.pos = outside;
	if (x >= 0 && x < end) { o.pos = vec4f(o.uv.x * 2.0 - 1.0, 1.0 - o.uv.y * 2.0, 0.0, 1.0); }
	return o;
}

fn offPicture(p: vec2i) -> bool { return any(p < vec2i(0)) || any(p >= vec2i(frame.size.xy)); }

fn depthAt(p: vec2i) -> vec2f {
	if (offPicture(p)) { return vec2f(0.0); }
	return textureLoad(depthMap, p, 0).xy;
}

const kTaps = 20;			// on either side
const kMaxPixels = 60.0;	// the widest blur

// The wide blurs stop at every edge, and where two bodies melt into one that
// leaves cracks a pixel or two wide: this closes them.
fn closeCracks(p: vec2i, here: vec2f) -> vec2f {
	let range = max(here.y * 2.5, 1e-4);
	var sum = here.x;
	var weight = 1.0;
	for (var y = -2; y <= 2; y++) {
		for (var x = -2; x <= 2; x++) {
			let d = depthAt(p + vec2i(x, y)).x;
			if ((x == 0 && y == 0) || d <= 0.0 || depthAt(p - vec2i(x, y)).x <= 0.0 || abs(d - here.x) > range) { continue; }
			let w = exp(-0.25 * f32(x * x + y * y));
			sum += d * w;
			weight += w;
		}
	}
	return vec2f(sum / weight, here.y);
}

// One direction of a blur that keeps to the body of liquid it starts on.
@fragment fn smoothFS(i: ScreenOut) -> @location(0) vec2f {
	let p = vec2i(i.uv * frame.size.xy);
	let here = depthAt(p);
	if (here.x <= 0.0) { return vec2f(0.0); }
	if (pc.ball.x > 0.5) { return closeCracks(p, here); }
	let sigma = here.y * pc.tint.z;
	var pixels = min(sigma * abs(frame.proj.y) * 0.5 * frame.size.y / here.x, kMaxPixels * 0.5);
	pixels = max(pixels, 1.2);	// or the steps of the taps before stay
	let reach = pixels * 2.0;
	let stride = max(reach / f32(kTaps), 1.0);
	let range = max(here.y * 5.0, 1e-4);
	var sum = here.x;
	var weight = 1.0;
	let dir = pc.tint.xy;
	for (var k = 1; k <= kTaps; k++) {
		let at = floor(f32(k) * stride + 0.5);
		if (at > reach + 0.5) { break; }
		let w = exp(-0.5 * at * at / (pixels * pixels));
		let a = depthAt(p + vec2i(dir * at)).x;
		let b = depthAt(p - vec2i(dir * at)).x;
		// Both sides or neither: one alone would tilt the surface at its edge.
		if (a <= 0.0 || b <= 0.0 || a < here.x - range || b < here.x - range) { continue; }
		sum += (min(a, here.x + range) + min(b, here.x + range)) * w;
		weight += 2.0 * w;
	}
	return vec2f(sum / weight, here.y);
}

// One direction of a plain blur of both sums. Pixels a solid hides don't count.
@fragment fn softenFS(i: ScreenOut) -> SumsOut {
	let p = vec2i(i.uv * frame.size.xy);
	var o: SumsOut;
	o.color = textureLoad(colorSum, p, 0);
	o.look = textureLoad(lookSum, p, 0);
	let here = depthAt(p);
	if (here.x <= 0.0 || o.color.a <= 1e-3) { return o; }
	let second = pc.tint.w > 0.5;
	if (!second) { o.look.w = 1.0; }
	let pixels = min(here.y * pc.tint.z * abs(frame.proj.y) * 0.5 * frame.size.y / here.x, 24.0);
	let dir = vec2i(pc.tint.xy);
	let count = 8;
	let stride = max(pixels * 2.0 / f32(count), 1.0);
	var weight = 1.0;
	for (var k = -count; k <= count; k++) {
		if (k == 0) { continue; }
		let at = i32(floor(f32(k) * stride + 0.5));
		let q = p + dir * at;
		if (offPicture(q)) { continue; }
		let c = textureLoad(colorSum, q, 0);
		if (c.a <= 0.0) {
			let solid = frame.proj.w / max(textureLoad(nearest, q, 0) + frame.proj.z, 1e-6);
			if (solid < here.x) { continue; }
		}
		let w = exp(-0.5 * f32(at * at) / (pixels * pixels));
		o.color += c * w;
		var l = textureLoad(lookSum, q, 0);
		if (!second) { l.w = select(0.0, 1.0, c.a > 0.0); }
		o.look += l * w;
		weight += w;
	}
	o.color /= weight;
	o.look /= weight;
	return o;
}

fn viewAt(p: vec2i, d: f32) -> vec3f {
	let ndc = (vec2f(p) + 0.5) * frame.size.zw * 2.0 - 1.0;
	return vec3f(ndc / frame.proj.xy, -1.0) * d;
}

// The step to a neighbour, on the side where the surface goes on.
fn slope(p: vec2i, here: vec3f, way: vec2i, range: f32) -> vec3f {
	let a = depthAt(p + way).x;
	let b = depthAt(p - way).x;
	let hasA = a > 0.0 && abs(a + here.z) < range;
	let hasB = b > 0.0 && abs(b + here.z) < range;
	if (hasA && hasB) { return viewAt(p + way, a) - viewAt(p - way, b); }
	if (hasA) { return viewAt(p + way, a) - here; }
	if (hasB) { return here - viewAt(p - way, b); }
	return viewAt(p + way, -here.z) - here;
}

fn toLinear(c: vec3f) -> vec3f { return pow(max(c, vec3f(0.0)), vec3f(2.2)); }
fn toDisplay(c: vec3f) -> vec3f { return pow(max(c, vec3f(0.0)), vec3f(1.0 / 2.2)); }

// What the liquid mirrors: a dim room, lighter above, with a wide soft lamp
// where the light comes from.
fn mirrored(r: vec3f) -> vec3f {
	let room = toLinear(frame.sky.rgb);
	let above = room * 1.5 + vec3f(0.34, 0.42, 0.52);
	let below = room * 0.5 + vec3f(0.015, 0.018, 0.022);
	let c = mix(below, above, smoothstep(-0.25, 0.85, r.y));
	let lamp = smoothstep(0.80, 0.95, dot(r, frame.light.xyz));
	return c + vec3f(1.5, 1.45, 1.35) * lamp;
}

struct SurfaceOut {
	@location(0) color: vec4f,
	@builtin(frag_depth) z: f32,
};

@fragment fn surfaceFS(i: ScreenOut) -> SurfaceOut {
	let p = vec2i(i.uv * frame.size.xy);
	let here = depthAt(p);
	let color = textureLoad(colorSum, p, 0);
	var look = textureLoad(lookSum, p, 0);
	// The outline runs where liquid is two thirds of what is around: a
	// little inside the balls, which are drawn as much too large.
	let inside = saturate((look.w - 0.64) / max(fwidth(look.w), 1e-3) + 0.5);
	if (here.x <= 0.0 || color.a <= 1e-3 || inside <= 0.0) { discard; }
	look /= max(color.a, 1e-3);
	let thick = color.a;
	let radius = max(here.y, 1e-5);

	let at = viewAt(p, here.x);
	let range = radius * 4.0;
	var n = normalize(cross(slope(p, at, vec2i(1, 0), range), slope(p, at, vec2i(0, 1), range)));
	if (n.z < 0.0) { n = -n; }
	let v = normalize(-at);
	// to the world, where the light and the room are: the inverse of a turn
	// is its transpose, and v * M is transpose(M) * v
	let turn = mat3x3f(frame.view[0].xyz, frame.view[1].xyz, frame.view[2].xyz);
	let worldN = n * turn;
	let worldV = v * turn;
	let l = frame.light.xyz;

	let base = toLinear(color.rgb / max(color.a, 1e-3));
	// As many layers of its colour as there are balls: alpha 1 is paint or
	// lava, a low one clear water.
	let murk = 1.0 - pow(1.0 - min(look.x, 0.995), thick * 0.3);
	let tint = exp(-(1.0 - base) * thick * 0.18);

	let diffuse = saturate(dot(worldN, l) * 0.75 + 0.25);
	let body = base * (0.30 + 0.25 * (0.5 + 0.5 * worldN.y) + 0.95 * diffuse) + base * look.y;

	let fresnel = 0.04 + 0.96 * pow(1.0 - saturate(dot(n, v)), 4.0);
	let mirror = mirrored(reflect(-worldV, worldN));
	let shine = pow(saturate(dot(worldN, normalize(l + worldV))), 240.0) * 2.5;

	// Bent by the surface: what is seen moves against its slope, further
	// through deep liquid.
	let bend = radius * min(thick, 5.0) * 0.9 * frame.proj.x * 0.5 / max(here.x, 1e-4);
	var uv = i.uv + vec2f(-n.x, n.y * frame.size.x * frame.size.w) * bend;
	// something in front of the liquid is not behind it
	if (depthAt(vec2i(uv * frame.size.xy)).x <= 0.0) { uv = i.uv; }
	// half a pixel inside the scene's part: the editor's panels are around it
	uv = clamp(uv, frame.size.zw * 0.5, 1.0 - frame.size.zw * 0.5);
	let behind = toLinear(textureSampleLevel(backdrop, backdropSampler, frame.backdrop.xy + uv * frame.backdrop.zw, 0.0).rgb) * tint;
	let c = mix(mix(behind, body, murk), mirror, fresnel) + shine;
	let edge = inside * saturate(look.z);
	var o: SurfaceOut;
	o.color = vec4f(toDisplay(c) * edge, edge);
	// Smoothing may push the surface a little into what it lies on.
	let front = max(here.x - radius, 1e-4);
	o.z = saturate(frame.proj.w / front - frame.proj.z);
	return o;
}
)wgsl";

} // namespace fx::web
