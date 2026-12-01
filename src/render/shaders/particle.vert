#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

// per instance
layout(location = 0) in vec4 inPosSize;		// xyz, size
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec4 inVelRot;		// velocity, rotation in degrees

layout(push_constant) uniform Batch {
	vec4 tint;
	vec4 params;	// x: stretch, y: blend mode
} pc;

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;

void main()
{
	// two triangles from the vertex index
	const vec2 corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
	vec2 c = corners[gl_VertexIndex];
	vUV = c * 0.5 + 0.5;
	vColor = inColor * pc.tint;

	vec3 pos = inPosSize.xyz;
	float size = inPosSize.w * 0.5;
	vec3 right = cam.camRight.xyz;
	vec3 up = cam.camUp.xyz;
	vec3 vel = inVelRot.xyz;
	float stretch = pc.params.x;

	vec3 viewDir = normalize(pos - cam.camPos.xyz);
	vec3 along = vel - dot(vel, viewDir) * viewDir;
	float speed = length(along);
	if (stretch > 0.0 && speed > 1e-4) {
		// the quad's long side follows the motion on screen
		vec3 axis = along / speed;
		vec3 side = normalize(cross(axis, viewDir));
		float len = size * (1.0 + stretch * length(vel));
		pos += side * c.x * size + axis * c.y * len;
	} else {
		float a = radians(inVelRot.w);
		float s = sin(a), co = cos(a);
		vec2 r = vec2(c.x * co - c.y * s, c.x * s + c.y * co);
		pos += (right * r.x + up * r.y) * size;
	}
	gl_Position = cam.viewProj * vec4(pos, 1.0);
}
