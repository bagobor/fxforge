#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

// Mesh particles: a model drawn once per particle.

// per vertex
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
// per instance
layout(location = 3) in vec4 inPosSize;		// xyz, size (a scale on the model)
layout(location = 4) in vec4 inColor;
layout(location = 5) in vec4 inRotation;	// quaternion xyzw
layout(location = 6) in vec4 inExtra;		// y: erosion, z: a random number

PARTICLE_BATCH;

layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec2 vUV;
layout(location = 2) out vec3 vWorld;
layout(location = 3) out vec4 vColor;
layout(location = 4) out vec4 vLocal;		// xyz: position in the model, w: erosion

vec3 rotate(vec4 q, vec3 v)
{
	return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

void main()
{
	mat3 nodeRot = transpose(mat3(pc.node[0].xyz, pc.node[1].xyz, pc.node[2].xyz));
	vec3 offset = vec3(pc.node[0].w, pc.node[1].w, pc.node[2].w);
	vec3 local = nodeRot * inPos + offset;
	vec3 world = inPosSize.xyz + rotate(inRotation, local * inPosSize.w);
	vNormal = rotate(inRotation, nodeRot * inNormal);
	vUV = inUV;
	vWorld = world;
	vColor = inColor * pc.tint * pc.base;
	vLocal = vec4(local + inExtra.z * 7.0, inExtra.y);
	gl_Position = cam.viewProj * vec4(world, 1.0);
}
