#include "common.glsl"
#include "shadow_common.glsl"

// mesh.vert's skinning, into a shadow cube.

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in uvec4 inJoints;
layout(location = 4) in vec4 inWeights;

layout(set = 0, binding = 1) readonly buffer Joints { mat4 joints[]; };

layout(push_constant) uniform Draw {
	mat4 model;
	vec4 color;
	vec4 emissive;
	ivec4 info;		// x: joint offset or -1, z: joint count, w: the view without multiview
} pc;

layout(location = 0) out vec3 vWorld;
layout(location = 1) flat out int vView;
layout(location = 2) out float vAlpha;
layout(location = 3) out vec2 vUV;
layout(location = 4) out vec4 vLocal;
layout(location = 5) flat out float vEdge;

void main()
{
	mat4 skin = mat4(1.0);
	if (pc.info.x >= 0) {
		int o = pc.info.x;
		ivec4 j = min(ivec4(inJoints), ivec4(pc.info.z - 1)) + o;
		skin = inWeights.x * joints[j.x]
			+ inWeights.y * joints[j.y]
			+ inWeights.z * joints[j.z]
			+ inWeights.w * joints[j.w];
	}
#ifdef MULTIVIEW
	int view = int(gl_ViewIndex);
#else
	int view = pc.info.w;
#endif
	vec4 world = pc.model * skin * vec4(inPos, 1.0);
	vWorld = world.xyz;
	vView = view;
	vAlpha = pc.color.a;
	vUV = inUV;
	vLocal = vec4(0.0);
	vEdge = 0.0;
	gl_Position = shadow.faceViewProj[view] * world;
}
