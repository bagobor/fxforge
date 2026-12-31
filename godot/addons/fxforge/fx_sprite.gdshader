// FX Forge baked sprite particles: one instance per particle slot. The slot's
// state at two frames comes from the data texture and is blended here; the
// rest follows the particle shaders of FX Forge's own renderer
// (src/render/shaders/fx.slang).
//
// FxEffect swaps the render_mode line and the FX_ defines for each blend and
// shading mode.
shader_type spatial;
render_mode blend_mix, unshaded, depth_draw_never, cull_disabled, skip_vertex_transform, shadows_disabled;
// FX_DEFINES

// Per frame: texel (0, y) is the emitter's up axis. Per slot, four rows:
// position and size; colour; velocity and rotation in degrees; tile, erosion,
// a random number and a state (0 = empty, else 1 + times wrapped round a loop).
uniform sampler2D fx_data : filter_nearest, repeat_disable;
uniform sampler2D fx_tex : filter_linear, repeat_disable;
uniform int fx_row = 0;			// the clip's first frame in the texture
uniform int fx_last = 0;		// the clip's last frame, from its first
uniform float fx_frame = 0.0;	// where playback is, in frames from the clip's first
uniform float fx_pass = 1000000.0;	// a loop's lap: particles that wrapped more often are not there yet
uniform float fx_alpha = 1.0;
uniform float fx_size = 1.0;	// a parameter's share of the size
uniform vec4 fx_tint = vec4(1.0);
uniform float fx_stretch = 0.0;
uniform int fx_orient = 0;		// camera, velocity, horizontal, vertical
uniform int fx_shading = 0;		// unlit, lit, rim
uniform int fx_blend = 0;		// alpha, additive, premultiplied, multiply, screen, subtract, cutout
uniform float fx_emissive = 0.0;
uniform vec2 fx_tiles = vec2(1.0);
uniform float fx_soft_edge = 0.1;
// FX Forge blends display colours; Godot blends light. A colour is raised to
// this power on the way out: 2.2 keeps one layer over black as it was made.
uniform float fx_gamma = 2.2;
uniform vec3 fx_light = vec3(0.4, 1.0, 0.6);	// towards the key light, in the world

varying vec2 v_uv;
varying vec4 v_color;
varying vec4 v_tile;
varying float v_erosion;
varying vec3 v_right;	// the quad's axes and place in the world, for lit sprites
varying vec3 v_up;
varying vec3 v_world;

vec3 fx_rotate(vec4 q, vec3 v) {
	return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

float fx_eroded(float value, float erosion, float edge) {
	edge = max(edge, 0.0001);
	float from = erosion * (1.0 + edge) - edge;
	return smoothstep(from, from + edge, value);
}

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

// A display colour as the renderer wants it. Compatibility (fx_gamma 0) blends
// display colours, as FX Forge does, but its own curve crushes the darkest
// ones, and faint layers would never add up: this lifts them by what it takes.
vec3 fx_out(vec3 c) {
	return fx_gamma > 0.0 ? pow(c, vec3(fx_gamma)) : c + 0.027 * exp(-10.0 * c);
}

void vertex() {
	vec2 corner = VERTEX.xy;	// a 2 x 2 quad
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
	// In both frames: blended. In one: shown for the half of the gap next to it.
	bool shown = (a0 && a1) || (a0 && s < 0.5) || (a1 && s >= 0.5);
	float w = a0 && a1 ? s : (a1 ? 1.0 : 0.0);
	vec4 pos_size = mix(texelFetch(fx_data, ivec2(slot, y0), 0), texelFetch(fx_data, ivec2(slot, y1), 0), w);
	vec4 color = mix(texelFetch(fx_data, ivec2(slot, y0 + 1), 0), texelFetch(fx_data, ivec2(slot, y1 + 1), 0), w);
	vec4 vel_rot = mix(texelFetch(fx_data, ivec2(slot, y0 + 2), 0), texelFetch(fx_data, ivec2(slot, y1 + 2), 0), w);
	float tile = floor((a0 ? e0.x : e1.x) + 0.5);	// a tile, not a quantity: not blended
	vec3 up_axis = mix(texelFetch(fx_data, ivec2(0, y0), 0).xyz, texelFetch(fx_data, ivec2(0, y1), 0).xyz, s);

	mat3 basis = mat3(MODEL_MATRIX);
	float scale = length(basis[0]);
	up_axis = basis * up_axis;
	up_axis = length(up_axis) > 0.0001 ? normalize(up_axis) : vec3(0.0, 1.0, 0.0);
	vec3 pos = (MODEL_MATRIX * vec4(pos_size.xyz, 1.0)).xyz;
	vec3 vel = basis * vel_rot.xyz;
	float size = pos_size.w * fx_size * 0.5 * scale;
	vec3 cam_pos = INV_VIEW_MATRIX[3].xyz;
	vec3 cam_right = normalize(INV_VIEW_MATRIX[0].xyz);
	vec3 cam_up = normalize(INV_VIEW_MATRIX[1].xyz);
	vec3 view_dir = normalize(pos - cam_pos);

	// The quad's two axes, with their lengths.
	vec3 right = cam_right * size;
	vec3 up = cam_up * size;
	float spin = 0.0;	// degrees the quad turns in its own plane
	if (fx_orient == 1) {
		// the quad's long side follows the motion on screen
		vec3 along = vel - dot(vel, view_dir) * view_dir;
		float speed = length(along);
		if (speed > 0.0001) {
			vec3 axis = along / speed;
			right = normalize(cross(axis, view_dir)) * size;
			up = axis * size * (1.0 + fx_stretch * length(vel_rot.xyz));
		} else {
			spin = vel_rot.w;
		}
	} else if (fx_orient == 2) {
		// Flat on the emitter's ground plane: right on +Z and top on +X under
		// the world's up, carried to the emitter's up by the shortest turn.
		vec3 n = up_axis;
		vec4 q = n.y < -0.9999 ? vec4(1.0, 0.0, 0.0, 0.0) : normalize(vec4(n.z, 0.0, -n.x, 1.0 + n.y));
		right = fx_rotate(q, vec3(0.0, 0.0, 1.0)) * size;
		up = fx_rotate(q, vec3(1.0, 0.0, 0.0)) * size;
		spin = vel_rot.w;
	} else if (fx_orient == 3) {
		// upright, turning about the up axis to face the camera
		vec3 side = cross(up_axis, view_dir);
		float len = length(side);
		right = (len > 0.0001 ? side / len : cam_right) * size;
		up = up_axis * size;
	} else {
		spin = vel_rot.w;
	}
	if (spin != 0.0) {
		float a = radians(spin);
		float sn = sin(a);
		float cs = cos(a);
		vec3 r0 = right;
		right = r0 * cs + up * sn;
		up = up * cs - r0 * sn;
	}
	if (!shown) {
		right = vec3(0.0);
		up = vec3(0.0);
	}

	vec2 tiles = max(fx_tiles, vec2(1.0));
	v_uv = vec2(corner.x * 0.5 + 0.5, 0.5 - corner.y * 0.5);	// the texture's top is the quad's up
	v_tile = vec4(vec2(tile - tiles.x * floor(tile / tiles.x), floor(tile / tiles.x)) / tiles, 1.0 / tiles);
	v_color = color * fx_tint;
	v_color.a *= fx_alpha;
	v_erosion = mix(e0.y, e1.y, w);
	v_right = right;
	v_up = up;
	v_world = pos + right * corner.x + up * corner.y;
	VERTEX = (VIEW_MATRIX * vec4(v_world, 1.0)).xyz;
	NORMAL = normalize((VIEW_MATRIX * vec4(-view_dir, 0.0)).xyz);
}

void fragment() {
	// Half a texel in from the tile's edge, so tiles do not bleed.
	vec2 inset = 0.5 / (vec2(textureSize(fx_tex, 0)) * v_tile.zw);
	vec2 uv = fx_tiles.x * fx_tiles.y > 1.5 ? clamp(v_uv, inset, 1.0 - inset) : v_uv;
	vec4 t = texture(fx_tex, v_tile.xy + uv * v_tile.zw);
	float texture_alpha = t.a;
	float erosion = fx_eroded(t.a, v_erosion, fx_soft_edge);
	t.a *= erosion;
	vec4 c = t * v_color;

#if defined(FX_LIT) || defined(FX_RIM)
	// Light the sprite as the half of a ball that faces the camera.
	vec2 p = vec2(v_uv.x, 1.0 - v_uv.y) * 2.0 - 1.0;
	float z = sqrt(max(1.0 - dot(p, p), 0.0));
	vec3 v = normalize(CAMERA_POSITION_WORLD - v_world);
	vec3 right = normalize(v_right);
	vec3 up = normalize(v_up);
	vec3 face = normalize(cross(right, up));
	if (dot(face, v) < 0.0) {
		face = -face;
	}
	vec3 n = normalize(right * p.x + up * p.y + face * z);
#endif
#ifdef FX_LIT
	c.rgb = fx_shade(c.rgb, n, v, 0.0, v_world, 0.5) + c.rgb * fx_emissive;
#endif
#ifdef FX_RIM
	// A glassy ball: bright at the silhouette, nearly clear in the middle.
	float rim = pow(1.0 - max(dot(n, v), 0.0), 1.2);
	float ball = 1.0 - smoothstep(0.94, 1.0, length(p));
	c.rgb *= 1.0 + fx_emissive;
	c.a = v_color.a * erosion * ball * mix(0.12 * texture_alpha, 1.0, rim);
#endif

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
