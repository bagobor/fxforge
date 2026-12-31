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

#ifdef FX_LIGHTS
// The effect's own lights, three texels each: position and reach; colour and
// a spot's inner edge; direction, one of the effect's metres long, and its
// outer edge. A reach of 0 ends the list.
uniform sampler2D fx_lights : filter_nearest, repeat_disable;

// What they bring to a matt surface, in display colour (lightsOn in fx.slang).
// `wrap` lets the light reach round to the far side, as it does in smoke.
vec3 fx_lights_on(vec3 world, vec3 n, float wrap) {
	vec3 sum = vec3(0.0);
	for (int i = 0; i < 16; i++) {
		vec4 at = texelFetch(fx_lights, ivec2(i, 0), 0);
		if (at.w <= 0.0) {
			break;
		}
		vec4 color = texelFetch(fx_lights, ivec2(i, 1), 0);
		vec4 dir = texelFetch(fx_lights, ivec2(i, 2), 0);
		vec3 to = at.xyz - world;
		float d = length(to);
		vec3 l = to / max(d, 0.0001);
		float x = min(d / at.w, 1.0);
		float window = 1.0 - x * x * x * x;
		float metre2 = max(dot(dir.xyz, dir.xyz), 0.000001);
		float cone = smoothstep(dir.w, color.w, -dot(l, dir.xyz) / sqrt(metre2));
		sum += color.rgb * (window * window * cone * metre2 / (metre2 + d * d)) * max((dot(n, l) + wrap) / (1.0 + wrap), 0.0);
	}
	return sum;
}
#else
vec3 fx_lights_on(vec3 world, vec3 n, float wrap) {
	return vec3(0.0);
}
#endif

// FX Forge's own lighting: a key light, a sky fill, the effect's lights and a
// small highlight, all on display colours. Godot's lights are left out, so an
// effect looks here as it did in the editor.
vec3 fx_shade(vec3 base, vec3 n, vec3 v, float specular, vec3 world, float wrap) {
	vec3 l = normalize(fx_light);
	float diffuse = max(dot(n, l), 0.0);
	float sky = 0.5 + 0.5 * n.y;
	vec3 h = normalize(l + v);
	float spec = pow(max(dot(n, h), 0.0), 32.0) * specular;
	return base * (0.25 + 0.2 * sky + 0.85 * diffuse + fx_lights_on(world, n, wrap)) + vec3(spec);
}

// Over-bright colours keep their hue and only partly wash out to white.
vec3 fx_rolloff(vec3 rgb) {
	float peak = max(rgb.r, max(rgb.g, rgb.b));
	if (peak > 1.0) {
		rgb = mix(rgb / peak, vec3(1.0), 0.3 * clamp((peak - 1.0) / 2.0, 0.0, 1.0));
	}
	return rgb;
}

// fx.slang samples this texture through an sRGB view. The source_color hint
// would do the same, but the Compatibility renderer leaves the numbers alone.
vec4 fx_base_texel(vec2 uv) {
	vec4 texel = texture(fx_tex, uv);
	return vec4(pow(texel.rgb, vec3(2.2)), texel.a);
}

// A display colour as the renderer wants it. Compatibility (fx_gamma 0) blends
// display colours, as FX Forge does, but its own curve crushes the darkest
// ones, and faint layers would never add up: this lifts them by what it takes.
vec3 fx_out(vec3 c) {
	return fx_gamma > 0.0 ? pow(c, vec3(fx_gamma)) : c + 0.027 * exp(-10.0 * c);
}

void vertex() {
	v_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	v_normal = mat3(MODEL_MATRIX) * NORMAL;
}

void fragment() {
	vec4 base = fx_base_texel(UV) * fx_color;
	vec3 rgb = base.rgb;
	if (fx_emissive.w < 0.5) {
		vec3 n = normalize(v_normal);
		vec3 v = normalize(CAMERA_POSITION_WORLD - v_world);
		if (dot(n, v) < 0.0) {
			n = -n;	// double-sided
		}
		rgb = fx_shade(base.rgb, n, v, 0.25, v_world, 0.0);
	}
	vec4 c = clamp(vec4(fx_rolloff(rgb + fx_emissive.rgb), base.a), vec4(0.0), vec4(1.0));
#if defined(FX_CUTOUT)
	if (c.a < 0.5) {
		discard;
	}
	ALBEDO = fx_out(c.rgb);
#elif defined(FX_SOLID)
	ALBEDO = fx_out(c.rgb);
#else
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
