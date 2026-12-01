#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

layout(set = 1, binding = 0) uniform sampler2D tex;

layout(push_constant) uniform Batch {
	vec4 tint;
	vec4 params;
} pc;

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 0) out vec4 outColor;

void main()
{
	vec4 c = texture(tex, vUV) * vColor;
	if (c.a <= 0.002) discard;
	outColor = blendOutput(c, int(pc.params.y));
}
