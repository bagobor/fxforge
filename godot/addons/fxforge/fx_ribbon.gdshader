// FX Forge ribbons: the band along a recorded path (ribbonVS in
// src/render/shaders/fx.slang). The mesh is a row of quads, one for each two
// neighbouring points: VERTEX is the first point's number, which end, which
// side.
//
// The points of a path stay where they are while its head moves on. So this
// draws the next recorded frame, whose path reaches further than playback has,
// and leaves out what lies ahead of it and what has grown too old.
shader_type spatial;
render_mode blend_mix, unshaded, depth_draw_never, cull_disabled, skip_vertex_transform, shadows_disabled;
// FX_DEFINES

// Per frame a row of points, four texels each: position and the path's share
// of the width; colour; direction (a blade's side) and metres from the head;
// age as a share of the span, 1 on a ribbon's last point, its lap, and the
// point's number from the head, counted from 1 (0 = no point).
uniform sampler2D fx_data : filter_nearest, repeat_disable;
uniform sampler2D fx_tex : filter_linear, repeat_enable;
uniform sampler2D fx_curves : filter_linear, repeat_disable;	// over the trail: colour; width and erosion
uniform int fx_row = 0;			// the frame's row in the texture
uniform float fx_back = 0.0;	// seconds from now to that frame
uniform float fx_lap = 0.0;		// 1 = the lap a loop crossfade brings in
uniform float fx_span = 1.0;	// seconds of path recorded
uniform float fx_trail = 1.0;	// seconds of it shown
uniform float fx_width = 1.0;
uniform bool fx_blade = false;	// flat in its own plane, not turned to the camera
uniform bool fx_metres = false;	// the texture repeats by the metre, not over the trail
uniform float fx_tiling = 1.0;
uniform float fx_scroll = 0.0;
uniform float fx_alpha = 1.0;
uniform vec4 fx_tint = vec4(1.0);
uniform int fx_blend = 0;		// alpha, additive, premultiplied, multiply, screen, subtract, cutout
uniform float fx_soft_edge = 0.1;
uniform float fx_gamma = 2.2;	// see fx_sprite.gdshader

varying vec2 v_uv;
varying vec4 v_color;
varying float v_erosion;

float fx_eroded(float value, float erosion, float edge) {
	edge = max(edge, 0.0001);
	float from = erosion * (1.0 + edge) - edge;
	return smoothstep(from, from + edge, value);
}

vec4 fx_point(int point, int part) {
	return texelFetch(fx_data, ivec2(point + 1, fx_row * 4 + part), 0);
}

vec3 fx_side(vec3 at, vec3 dir, vec3 cam_pos, vec3 cam_right) {
	vec3 side = cross(dir, normalize(at - cam_pos));
	float len = length(side);
	return len > 0.0001 ? side / len : cam_right;
}

// A display colour as the renderer wants it. Compatibility (fx_gamma 0) blends
// display colours, as FX Forge does, but its own curve crushes the darkest
// ones, and faint layers would never add up: this lifts them by what it takes.
vec3 fx_out(vec3 c) {
	return fx_gamma > 0.0 ? pow(c, vec3(fx_gamma)) : c + 0.027 * exp(-10.0 * c);
}

void vertex() {
	int point = int(VERTEX.x + 0.5);
	bool next = VERTEX.y > 0.5;
	vec4 e0 = fx_point(point, 3);
	vec4 e1 = fx_point(point + 1, 3);
	float age0 = e0.x * fx_span - fx_back;
	float age1 = e1.x * fx_span - fx_back;
	bool shown = e0.w > 0.5 && e0.y < 0.5 && abs(e0.z - fx_lap) < 0.5 && age1 > 0.0 && age0 < fx_trail;

	// Where between the two points this end is: at its own, unless the head or
	// the end of the trail lies between them.
	float gap = max(age1 - age0, 0.000001);
	float k = next ? clamp((fx_trail - age0) / gap, 0.0, 1.0) : clamp(-age0 / gap, 0.0, 1.0);
	float age = mix(age0, age1, k);
	float along = clamp(age / fx_trail, 0.0, 1.0);
	vec4 p0 = fx_point(point, 0);
	vec4 p = mix(p0, fx_point(point + 1, 0), k);
	vec4 d0 = fx_point(point, 2);
	vec4 d = mix(d0, fx_point(point + 1, 2), k);

	mat3 basis = mat3(MODEL_MATRIX);
	float scale = length(basis[0]);
	vec3 at = (MODEL_MATRIX * vec4(p.xyz, 1.0)).xyz;
	vec3 cam_pos = INV_VIEW_MATRIX[3].xyz;
	vec3 cam_right = normalize(INV_VIEW_MATRIX[0].xyz);
	vec3 dir = basis * d.xyz;
	dir = length(dir) > 0.0000001 ? normalize(dir) : vec3(0.0);
	vec3 side = dir;
	if (!fx_blade) {
		side = fx_side(at, dir, cam_pos, cam_right);
		// Where the trail turns back as seen, its sides change places: keep
		// the strip from crossing itself.
		vec3 dir0 = basis * d0.xyz;
		vec3 at0 = (MODEL_MATRIX * vec4(p0.xyz, 1.0)).xyz;
		if (next && dot(side, fx_side(at0, dir0, cam_pos, cam_right)) < 0.0) {
			side = -side;
		}
	}

	float place = along;
	if (fx_metres) {
		// Metres count from where the head is now, a little way into the path.
		float ahead = 0.0;
		int head = point - int(e0.w - 0.5);
		for (int i = head; i <= point && i < head + 16; i++) {
			float a = fx_point(i, 3).x * fx_span - fx_back;
			float b = fx_point(i + 1, 3).x * fx_span - fx_back;
			if (b > 0.0) {
				ahead = mix(fx_point(i, 2).w, fx_point(i + 1, 2).w, clamp(-a / max(b - a, 0.000001), 0.0, 1.0));
				break;
			}
		}
		place = (d.w - ahead) * scale;
	}

	float texel = (along * 63.0 + 0.5) / 64.0;
	vec4 over = textureLod(fx_curves, vec2(texel, 0.25), 0.0);
	vec4 shape = textureLod(fx_curves, vec2(texel, 0.75), 0.0);
	float half_width = shown ? 0.5 * fx_width * shape.x * p.w * scale : 0.0;
	v_uv = vec2(place * fx_tiling - fx_scroll, 0.5 - VERTEX.z * 0.5);
	v_color = mix(fx_point(point, 1), fx_point(point + 1, 1), k) * over * fx_tint;
	v_color.a *= fx_alpha;
	v_erosion = shape.y;
	// with no strip here, both ends sit on one spot
	vec3 world = shown ? at + side * (half_width * VERTEX.z) : (MODEL_MATRIX * vec4(0.0, 0.0, 0.0, 1.0)).xyz;
	VERTEX = (VIEW_MATRIX * vec4(world, 1.0)).xyz;
	NORMAL = vec3(0.0, 0.0, 1.0);
}

void fragment() {
	// The texture repeats along the ribbon only: half a texel in from its sides.
	float inset = 0.5 / float(textureSize(fx_tex, 0).y);
	vec4 t = texture(fx_tex, vec2(v_uv.x, clamp(v_uv.y, inset, 1.0 - inset)));
	t.a *= fx_eroded(t.a, v_erosion, fx_soft_edge);
	vec4 c = t * v_color;

	// What FX Forge's 8-bit target keeps.
	c = clamp(c, vec4(0.0), vec4(1.0));
#ifdef FX_CUTOUT
	if (c.a < 0.5) {
		discard;
	}
	ALBEDO = fx_out(c.rgb);
#else
	if (c.a <= 0.002) {
		discard;
	}
	if (fx_blend == 1 || fx_blend == 5) {
		// additive, subtract: the colour, scaled by its alpha, goes straight in
		ALBEDO = fx_out(c.rgb * c.a);
		ALPHA = 1.0;
	} else if (fx_blend == 2) {
		ALBEDO = fx_gamma > 0.0 ? fx_out(c.rgb) * c.a : fx_out(c.rgb * c.a);
		ALPHA = c.a;
	} else if (fx_blend == 3) {
		ALBEDO = fx_out(mix(vec3(1.0), c.rgb, c.a));
		ALPHA = 1.0;
	} else if (fx_blend == 4) {
		// Screen has no blend mode here: add the colour and let it hide what
		// is behind by as much as its weakest channel.
		vec3 lit = fx_out(c.rgb * c.a);
		ALBEDO = lit;
		vec3 hides = fx_gamma > 0.0 ? lit : c.rgb * c.a;
		ALPHA = min(hides.r, min(hides.g, hides.b));
	} else {
		ALBEDO = fx_out(c.rgb);
		ALPHA = c.a;
	}
#endif
}
