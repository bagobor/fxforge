#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

layout(set = 1, binding = 0) uniform sampler2D baseTex;

layout(push_constant) uniform Draw {
	mat4 model;
	vec4 color;
	vec4 emissive;
	ivec4 info;
} pc;

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec2 vUV;
layout(location = 2) in vec3 vWorld;
layout(location = 0) out vec4 outColor;

void main()
{
	vec4 base = texture(baseTex, vUV) * pc.color;
	if (pc.info.y == BLEND_CUTOUT && base.a < kCutoutAlpha) discard;
	vec3 rgb;
	if (pc.emissive.w > 0.5) {
		rgb = base.rgb;
	} else {
		vec3 n = normalize(vNormal);
		vec3 v = normalize(cam.camPos.xyz - vWorld);
		if (dot(n, v) < 0.0) n = -n;	// double-sided
		rgb = shade(base.rgb, n, v, 0.25);
	}
	rgb = finalColor(rgb + pc.emissive.rgb, base.a, pc.info.y);
	outColor = blendOutput(vec4(rgb, base.a), pc.info.y);
}
