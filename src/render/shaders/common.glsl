// Shared by every 3D shader.

layout(set = 0, binding = 0) uniform Camera {
	mat4 viewProj;
	vec4 camPos;		// xyz
	vec4 camRight;		// xyz
	vec4 camUp;			// xyz
	vec4 lightDir;		// xyz: towards the light
} cam;

// Blend modes, as fx::BlendMode.
const int BLEND_ALPHA = 0;
const int BLEND_ADDITIVE = 1;
const int BLEND_PREMULTIPLIED = 2;
const int BLEND_MULTIPLY = 3;
const int BLEND_SCREEN = 4;
const int BLEND_SUBTRACT = 5;
const int BLEND_CUTOUT = 6;		// no blending: fragment shaders discard below kCutoutAlpha
const float kCutoutAlpha = 0.5;

// Particle looks, as fx::ParticleOrient and fx::ParticleShading.
const int ORIENT_CAMERA = 0;
const int ORIENT_VELOCITY = 1;
const int ORIENT_HORIZONTAL = 2;
const int ORIENT_VERTICAL = 3;
const int SHADING_UNLIT = 0;
const int SHADING_LIT = 1;
const int SHADING_RIM = 2;

// What every particle batch pushes; sprites ignore `node` and `base`.
#define PARTICLE_BATCH \
	layout(push_constant) uniform Batch { \
		vec4 tint; \
		vec4 params;	/* x: stretch, y: blend mode, z: orientation, w: shading */ \
		vec4 up;		/* xyz: the emitter's up axis, w: emissive */ \
		vec4 atlas;		/* x, y: tiles, z: erosion edge width */ \
		vec4 base;		/* mesh particles: material base colour */ \
		vec4 node[3];	/* mesh particles: rows of the node's matrix */ \
	} pc

// The lighting meshes and lit particles share: a key light, a sky fill and,
// for meshes, a small highlight.
vec3 shade(vec3 base, vec3 n, vec3 v, float specular)
{
	vec3 l = normalize(cam.lightDir.xyz);
	float diffuse = max(dot(n, l), 0.0);
	float sky = 0.5 + 0.5 * n.y;
	vec3 h = normalize(l + v);
	float spec = pow(max(dot(n, h), 0.0), 32.0) * specular;
	return base * (0.25 + 0.2 * sky + 0.85 * diffuse) + vec3(spec);
}

// Over-bright colours keep their hue (scaled back by the largest channel)
// and only partly wash out to white, instead of clipping.
vec3 rolloff(vec3 rgb)
{
	float peak = max(rgb.r, max(rgb.g, rgb.b));
	if (peak > 1.0)
		rgb = mix(rgb / peak, vec3(1.0), 0.3 * clamp((peak - 1.0) / 2.0, 0.0, 1.0));
	return rgb;
}

// Where the colour goes, set per pipeline: 0 is the window, which takes
// display colours, so over-bright ones are rolled off here; 1 is a linear HDR
// target that is exposed and tonemapped later (the vsd-render backend), so
// display colours are converted to linear and over-bright ones are kept.
layout(constant_id = 0) const int kLinearOutput = 0;

vec3 toLinear(vec3 rgb)
{
	return pow(max(rgb, vec3(0.0)), vec3(2.2));
}

// vsd's sRGB tonemap is Reinhard, x / (1 + x), over the whole frame, so a
// colour written as it is comes out dimmer there (white at half). Effects are
// authored to look as they do in the window, so colours bound for the linear
// target are expanded by the curve's inverse first. At coverage `alpha` over a
// dark background the window shows alpha * l; writing l / (1 - alpha * l)
// lands there too, so faint and half-covered colours are not over-brightened.
// The gain stops at 8, past which colours grow linearly, so over-bright ones
// and additive stacks still brighten. Multiply is a factor, not a light, and
// is left alone.
vec3 untonemap(vec3 l, float alpha, int mode)
{
	return mode == BLEND_MULTIPLY ? l : l / max(1.0 - clamp(alpha, 0.0, 1.0) * l, vec3(0.125));
}

// A lit or emissive colour at coverage `alpha`, ready for the target.
vec3 finalColor(vec3 rgb, float alpha, int mode)
{
	return kLinearOutput != 0 ? untonemap(toLinear(rgb), alpha, mode) : rolloff(rgb);
}

// A colour drawn as it is in the window (no roll-off there), ready for the target.
vec3 plainColor(vec3 rgb, float alpha, int mode)
{
	return kLinearOutput != 0 ? untonemap(toLinear(rgb), alpha, mode) : rgb;
}

// How much of a texel is left at an erosion of 0 (all) .. 1 (none): the
// faintest parts of `value` go first, over a soft edge.
float eroded(float value, float erosion, float edge)
{
	edge = max(edge, 1e-4);
	float from = erosion * (1.0 + edge) - edge;
	return smoothstep(from, from + edge, value);
}

// The colour a fragment writes for its blend mode's fixed-function setup.
vec4 blendOutput(vec4 c, int mode)
{
	if (mode == BLEND_PREMULTIPLIED || mode == BLEND_SCREEN)
		return vec4(c.rgb * c.a, c.a);
	if (mode == BLEND_CUTOUT)
		return vec4(c.rgb, 1.0);
	if (mode == BLEND_MULTIPLY)
		return vec4(mix(vec3(1.0), c.rgb, c.a), 1.0);
	return c;
}
