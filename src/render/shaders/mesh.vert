#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in uvec4 inJoints;
layout(location = 4) in vec4 inWeights;

layout(set = 0, binding = 1) readonly buffer Joints { mat4 joints[]; };

layout(push_constant) uniform Draw {
	mat4 model;
	vec4 color;		// material base colour times track tint
	vec4 emissive;	// rgb: material emissive + base * track emissive; w: unlit
	ivec4 info;		// x: joint offset or -1, y: blend mode, z: joint count
} pc;

layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec2 vUV;
layout(location = 2) out vec3 vWorld;

void main()
{
	mat4 skin = mat4(1.0);
	if (pc.info.x >= 0) {
		// Clamp the indices: a glTF file may name joints its skin doesn't have.
		int o = pc.info.x;
		ivec4 j = min(ivec4(inJoints), ivec4(pc.info.z - 1)) + o;
		skin = inWeights.x * joints[j.x]
			+ inWeights.y * joints[j.y]
			+ inWeights.z * joints[j.z]
			+ inWeights.w * joints[j.w];
	}
	vec4 world = pc.model * skin * vec4(inPos, 1.0);
	vNormal = mat3(pc.model * skin) * inNormal;
	vUV = inUV;
	vWorld = world.xyz;
	gl_Position = cam.viewProj * world;
}
