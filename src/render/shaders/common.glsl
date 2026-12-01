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

// The colour a fragment writes for its blend mode's fixed-function setup.
vec4 blendOutput(vec4 c, int mode)
{
	if (mode == BLEND_PREMULTIPLIED)
		return vec4(c.rgb * c.a, c.a);
	if (mode == BLEND_MULTIPLY)
		return vec4(mix(vec3(1.0), c.rgb, c.a), 1.0);
	return c;
}
