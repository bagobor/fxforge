#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

layout(location = 0) in vec4 vColor;
layout(location = 0) out vec4 outColor;

void main()
{
	// Guides, not effects: plain linear, as they are not meant to glow.
	outColor = vec4(kLinearOutput != 0 ? toLinear(vColor.rgb) : vColor.rgb, vColor.a);
}
