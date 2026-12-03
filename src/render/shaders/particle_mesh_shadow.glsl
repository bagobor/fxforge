#include "common.glsl"
#include "shadow_common.glsl"

// particle_mesh.vert's placement, into a shadow cube. shadow.frag drops what
// is under half opacity or eroded.

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec4 inPosSize;
layout(location = 4) in vec4 inColor;
layout(location = 5) in vec4 inRotation;
layout(location = 6) in vec4 inExtra;

PARTICLE_BATCH;	// atlas.w: the view without multiview

layout(location = 0) out vec3 vWorld;
layout(location = 1) flat out int vView;
layout(location = 2) out float vAlpha;
layout(location = 3) out vec2 vUV;
layout(location = 4) out vec4 vLocal;
layout(location = 5) flat out float vEdge;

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
#ifdef MULTIVIEW
	int view = int(gl_ViewIndex);
#else
	int view = int(pc.atlas.w);
#endif
	vWorld = world;
	vView = view;
	vAlpha = inColor.a * pc.tint.a * pc.base.a;
	vUV = inUV;
	vLocal = vec4(local + inExtra.z * 7.0, inExtra.y);	// as particle_mesh.vert
	vEdge = pc.atlas.z;
	gl_Position = shadow.faceViewProj[view] * vec4(world, 1.0);
}
