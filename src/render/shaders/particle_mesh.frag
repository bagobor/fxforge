#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

layout(set = 1, binding = 0) uniform sampler2D baseTex;

PARTICLE_BATCH;

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec2 vUV;
layout(location = 2) in vec3 vWorld;
layout(location = 3) in vec4 vColor;
layout(location = 4) in vec4 vLocal;
layout(location = 0) out vec4 outColor;

// A repeatable number per small cell of the model, so erosion eats it away
// in flecks.
float cellNoise(vec3 p)
{
	vec3 c = floor(p * 14.0);
	return fract(sin(dot(c, vec3(12.9898, 78.233, 37.719))) * 43758.5453);
}

void main()
{
	int mode = int(pc.params.y + 0.5);
	int shading = int(pc.params.w + 0.5);
	vec4 c = texture(baseTex, vUV) * vColor;
	if (vLocal.w > 0.0) {
		if (eroded(cellNoise(vLocal.xyz), vLocal.w, pc.atlas.z) < 0.5) discard;
	}
	if (shading != SHADING_UNLIT) {
		vec3 n = normalize(vNormal);
		vec3 v = normalize(cam.camPos.xyz - vWorld);
		if (dot(n, v) < 0.0) n = -n;	// double-sided
		if (shading == SHADING_LIT) {
			c.rgb = shade(c.rgb, n, v, 0.25) + c.rgb * pc.up.w;
		} else {
			float rim = pow(1.0 - max(dot(n, v), 0.0), 1.5);
			c.rgb *= 1.0 + pc.up.w;
			c.a *= 0.12 + 0.88 * rim;
		}
	}
	c.rgb = finalColor(c.rgb, c.a, mode);
	if (mode == BLEND_CUTOUT ? c.a < kCutoutAlpha : c.a <= 0.002) discard;
	outColor = blendOutput(c, mode);
}
