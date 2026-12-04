// FX Forge baked mesh particles: a model drawn once per particle slot, placed
// by the slot's position, size and rotation in the data texture. See
// fx_sprite.gdshader for the texture's layout.
shader_type spatial;
render_mode blend_mix, unshaded, depth_draw_never, cull_disabled, skip_vertex_transform, shadows_disabled;
// FX_DEFINES

uniform sampler2D fx_data : filter_nearest, repeat_disable;
uniform sampler2D fx_tex : filter_linear_mipmap, repeat_enable;	// the model's base colour texture
uniform int fx_row = 0;
uniform int fx_last = 0;
uniform float fx_frame = 0.0;
uniform float fx_pass = 1000000.0;
uniform float fx_alpha = 1.0;
uniform vec4 fx_tint = vec4(1.0);
uniform vec4 fx_base = vec4(1.0);	// the material's base colour
uniform mat4 fx_node = mat4(1.0);	// the mesh's place in its model
uniform int fx_blend = 0;
uniform float fx_emissive = 0.0;
uniform float fx_soft_edge = 0.1;
uniform float fx_gamma = 2.2;
uniform vec3 fx_light = vec3(0.4, 1.0, 0.6);	// towards the key light, in the world

varying vec4 v_color;
varying vec4 v_local;	// xyz: position in the model, w: erosion
varying vec3 v_normal;	// in the world
varying vec3 v_world;

vec3 fx_rotate(vec4 q, vec3 v) {
	return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

float fx_eroded(float value, float erosion, float edge) {
	edge = max(edge, 0.0001);
	float from = erosion * (1.0 + edge) - edge;
	return smoothstep(from, from + edge, value);
}

// FX Forge's own lighting: a key light, a sky fill and a small highlight, all
// on display colours. Godot's lights are left out, so an effect looks here as
// it did in the editor.
vec3 fx_shade(vec3 base, vec3 n, vec3 v, float specular) {
	vec3 l = normalize(fx_light);
	float diffuse = max(dot(n, l), 0.0);
	float sky = 0.5 + 0.5 * n.y;
	vec3 h = normalize(l + v);
	float spec = pow(max(dot(n, h), 0.0), 32.0) * specular;
	return base * (0.25 + 0.2 * sky + 0.85 * diffuse) + vec3(spec);
}

// A repeatable number per small cell of the model, so erosion eats it away
// in flecks.
float fx_cell_noise(vec3 p) {
	vec3 c = floor(p * 14.0);
	return fract(sin(dot(c, vec3(12.9898, 78.233, 37.719))) * 43758.5453);
}

// Over-bright colours keep their hue and only partly wash out to white.
vec3 fx_rolloff(vec3 rgb) {
	float peak = max(rgb.r, max(rgb.g, rgb.b));
	if (peak > 1.0) {
		rgb = mix(rgb / peak, vec3(1.0), 0.3 * clamp((peak - 1.0) / 2.0, 0.0, 1.0));
	}
	return rgb;
}

void vertex() {
	int slot = INSTANCE_ID + 1;
	int f0 = clamp(int(floor(fx_frame)), 0, fx_last);
	int f1 = min(f0 + 1, fx_last);
	float s = clamp(fx_frame - float(f0), 0.0, 1.0);
	int y0 = (fx_row + f0) * 4;
	int y1 = (fx_row + f1) * 4;
	vec4 e0 = texelFetch(fx_data, ivec2(slot, y0 + 3), 0);
	vec4 e1 = texelFetch(fx_data, ivec2(slot, y1 + 3), 0);
	bool a0 = e0.w > 0.5 && e0.w - 1.5 < fx_pass;
	bool a1 = e1.w > 0.5 && e1.w - 1.5 < fx_pass;
	bool shown = (a0 && a1) || (a0 && s < 0.5) || (a1 && s >= 0.5);
	float w = a0 && a1 ? s : (a1 ? 1.0 : 0.0);
	vec4 pos_size = mix(texelFetch(fx_data, ivec2(slot, y0), 0), texelFetch(fx_data, ivec2(slot, y1), 0), w);
	vec4 color = mix(texelFetch(fx_data, ivec2(slot, y0 + 1), 0), texelFetch(fx_data, ivec2(slot, y1 + 1), 0), w);
	// two quaternions for one turn can differ in sign: blend the near pair
	vec4 q0 = texelFetch(fx_data, ivec2(slot, y0 + 2), 0);
	vec4 q1 = texelFetch(fx_data, ivec2(slot, y1 + 2), 0);
	if (dot(q0, q1) < 0.0) {
		q1 = -q1;
	}
	vec4 q = mix(q0, q1, w);
	q = dot(q, q) > 0.000001 ? normalize(q) : vec4(0.0, 0.0, 0.0, 1.0);
	float erosion = mix(e0.y, e1.y, w);
	float random = a0 ? e0.z : e1.z;

	vec3 local = (fx_node * vec4(VERTEX, 1.0)).xyz;
	vec3 at = pos_size.xyz + fx_rotate(q, local * (shown ? pos_size.w : 0.0));
	vec3 normal = fx_rotate(q, mat3(fx_node) * NORMAL);
	v_color = color * fx_tint * fx_base;
	v_color.a *= fx_alpha;
	v_local = vec4(local + random * 7.0, erosion);
	v_world = (MODEL_MATRIX * vec4(at, 1.0)).xyz;
	v_normal = mat3(MODEL_MATRIX) * normal;
	VERTEX = (VIEW_MATRIX * vec4(v_world, 1.0)).xyz;
	NORMAL = normalize((VIEW_MATRIX * vec4(v_normal, 0.0)).xyz);
}

void fragment() {
	vec4 c = texture(fx_tex, UV) * v_color;
	if (v_local.w > 0.0 && fx_eroded(fx_cell_noise(v_local.xyz), v_local.w, fx_soft_edge) < 0.5) {
		discard;
	}
#if defined(FX_LIT) || defined(FX_RIM)
	vec3 n = normalize(v_normal);
	vec3 v = normalize(CAMERA_POSITION_WORLD - v_world);
	if (dot(n, v) < 0.0) {
		n = -n;	// double-sided
	}
#endif
#ifdef FX_LIT
	c.rgb = fx_shade(c.rgb, n, v, 0.25) + c.rgb * fx_emissive;
#endif
#ifdef FX_RIM
	float rim = pow(1.0 - max(dot(n, v), 0.0), 1.5);
	c.rgb *= 1.0 + fx_emissive;
	c.a *= 0.12 + 0.88 * rim;
#endif
	c.rgb = fx_rolloff(c.rgb);
	c = clamp(c, vec4(0.0), vec4(1.0));
#ifdef FX_CUTOUT
	if (c.a < 0.5) {
		discard;
	}
	ALBEDO = pow(c.rgb, vec3(fx_gamma));
#else
	if (c.a <= 0.002) {
		discard;
	}
	if (fx_blend == 1 || fx_blend == 5) {
		ALBEDO = pow(c.rgb * c.a, vec3(fx_gamma));
		ALPHA = 1.0;
	} else if (fx_blend == 2) {
		ALBEDO = pow(c.rgb, vec3(fx_gamma)) * c.a;
		ALPHA = c.a;
	} else if (fx_blend == 3) {
		ALBEDO = pow(mix(vec3(1.0), c.rgb, c.a), vec3(fx_gamma));
		ALPHA = 1.0;
	} else if (fx_blend == 4) {
		vec3 lit = pow(c.rgb * c.a, vec3(fx_gamma));
		ALBEDO = lit;
		ALPHA = max(lit.r, max(lit.g, lit.b));
	} else {
		ALBEDO = pow(c.rgb, vec3(fx_gamma));
		ALPHA = c.a;
	}
#endif
}
