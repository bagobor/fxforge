#version 450
#extension GL_GOOGLE_include_directive : require
#include "shadow_common.glsl"

// The light-space distance vsd-render's own casters write: from the view's
// light, over its far plane, into R (the pipeline masks the rest).

layout(location = 0) in vec3 vWorld;
layout(location = 1) flat in int vView;
layout(location = 2) in float vAlpha;

layout(location = 0) out vec4 outDistance;

void main()
{
	if (vAlpha < 0.5)
		discard;
	vec4 light = shadow.lightPos[vView / 6];
	outDistance = vec4(clamp(length(vWorld - light.xyz) / light.w, 0.0, 1.0), 0.0, 0.0, 0.0);
}
