#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"
#include "shadow_common.glsl"

// The light-space distance vsd-render's own casters write: from the view's
// light, over its far plane, into R (the pipeline masks the rest). The texels
// the colour pass would discard, or barely show, cast nothing: below half
// opacity after the base texture, and what erosion has eaten.

layout(set = 1, binding = 0) uniform sampler2D baseTex;

layout(location = 0) in vec3 vWorld;
layout(location = 1) flat in int vView;
layout(location = 2) in float vAlpha;
layout(location = 3) in vec2 vUV;
layout(location = 4) in vec4 vLocal;	// mesh particles: xyz the erosion cell, w the erosion (0: none)
layout(location = 5) flat in float vEdge;	// the erosion edge width

layout(location = 0) out vec4 outDistance;

float cellNoise(vec3 p)	// particle_mesh.frag's
{
	vec3 c = floor(p * 14.0);
	return fract(sin(dot(c, vec3(12.9898, 78.233, 37.719))) * 43758.5453);
}

void main()
{
	if (texture(baseTex, vUV).a * vAlpha < kCutoutAlpha)
		discard;
	if (vLocal.w > 0.0 && eroded(cellNoise(vLocal.xyz), vLocal.w, vEdge) < 0.5)
		discard;
	vec4 light = shadow.lightPos[vView / 6];
	outDistance = vec4(clamp(length(vWorld - light.xyz) / light.w, 0.0, 1.0), 0.0, 0.0, 0.0);
}
