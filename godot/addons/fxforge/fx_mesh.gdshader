// FX Forge baked mesh tracks: a model's surface, lit and blended as FX Forge's
// own renderer does it (meshFS in src/render/shaders/fx.slang). Godot skins
// the vertices before vertex() runs, so a baked clip plays through this too.
//
// FxEffect swaps the render_mode line and the FX_ defines for each blend mode.
shader_type spatial;
render_mode blend_mix, unshaded, depth_draw_opaque, cull_disabled, shadows_disabled;
// FX_DEFINES

uniform sampler2D fx_tex : filter_linear_mipmap, repeat_enable;	// the material's base colour texture
uniform vec4 fx_color = vec4(1.0);		// the material's base colour and the track's tint
uniform vec4 fx_emissive = vec4(0.0);	// rgb: light the surface gives off; w: 1 for unlit
uniform int fx_blend = 0;
uniform float fx_gamma = 2.2;
uniform vec3 fx_light = vec3(0.4, 1.0, 0.6);	// towards the key light, in the world

varying vec3 v_normal;	// in the world
varying vec3 v_world;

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

// Over-bright colours keep their hue and only partly wash out to white.
vec3 fx_rolloff(vec3 rgb) {
	float peak = max(rgb.r, max(rgb.g, rgb.b));
	if (peak > 1.0) {
		rgb = mix(rgb / peak, vec3(1.0), 0.3 * clamp((peak - 1.0) / 2.0, 0.0, 1.0));
	}
	return rgb;
}

void vertex() {
	v_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	v_normal = mat3(MODEL_MATRIX) * NORMAL;
}

void fragment() {
	vec4 base = texture(fx_tex, UV) * fx_color;
	vec3 rgb = base.rgb;
	if (fx_emissive.w < 0.5) {
		vec3 n = normalize(v_normal);
		vec3 v = normalize(CAMERA_POSITION_WORLD - v_world);
		if (dot(n, v) < 0.0) {
			n = -n;	// double-sided
		}
		rgb = fx_shade(base.rgb, n, v, 0.25);
	}
	vec4 c = clamp(vec4(fx_rolloff(rgb + fx_emissive.rgb), base.a), vec4(0.0), vec4(1.0));
#if defined(FX_CUTOUT)
	if (c.a < 0.5) {
		discard;
	}
	ALBEDO = pow(c.rgb, vec3(fx_gamma));
#elif defined(FX_SOLID)
	ALBEDO = pow(c.rgb, vec3(fx_gamma));
#else
	if (fx_blend == 1 || fx_blend == 5) {
		// additive, subtract: the colour, scaled by its alpha, goes straight in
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
