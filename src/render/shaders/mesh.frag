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
	vec3 rgb;
	if (pc.emissive.w > 0.5) {
		rgb = base.rgb;
	} else {
		vec3 n = normalize(vNormal);
		vec3 v = normalize(cam.camPos.xyz - vWorld);
		if (dot(n, v) < 0.0) n = -n;	// double-sided
		vec3 l = normalize(cam.lightDir.xyz);
		float diffuse = max(dot(n, l), 0.0);
		float sky = 0.5 + 0.5 * n.y;
		vec3 h = normalize(l + v);
		float spec = pow(max(dot(n, h), 0.0), 32.0) * 0.25;
		rgb = base.rgb * (0.25 + 0.2 * sky + 0.85 * diffuse) + vec3(spec);
	}
	rgb += pc.emissive.rgb;
	// over-bright colours keep their hue (scaled back by the largest
	// channel) and only partly wash out to white, instead of clipping
	float peak = max(rgb.r, max(rgb.g, rgb.b));
	if (peak > 1.0)
		rgb = mix(rgb / peak, vec3(1.0), 0.3 * clamp((peak - 1.0) / 2.0, 0.0, 1.0));
	outColor = blendOutput(vec4(rgb, base.a), pc.info.y);
}
