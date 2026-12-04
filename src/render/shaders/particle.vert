#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

// per instance
layout(location = 0) in vec4 inPosSize;		// xyz, size
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec4 inVelRot;		// velocity, rotation in degrees
layout(location = 3) in vec4 inExtra;		// x: atlas tile, y: erosion, z: a random number

PARTICLE_BATCH;

layout(location = 0) out vec2 vUV;			// within the tile, v down
layout(location = 1) out vec4 vColor;
layout(location = 2) out vec4 vTile;		// xy: the tile's corner, zw: its size, in texture space
layout(location = 3) out float vErosion;
layout(location = 4) out vec3 vRight;		// the quad's axes and where it is, for lit sprites
layout(location = 5) out vec3 vUp;
layout(location = 6) out vec3 vWorld;

vec3 rotate(vec4 q, vec3 v)
{
	return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

void main()
{
	// two triangles from the vertex index
	const vec2 corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
	vec2 c = corners[gl_VertexIndex];
	vUV = vec2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);	// the texture's top is the quad's up
	vColor = inColor * pc.tint;
	vErosion = inExtra.y;
	vec2 tiles = max(pc.atlas.xy, vec2(1.0));
	float tile = floor(inExtra.x + 0.5);
	vTile = vec4(vec2(mod(tile, tiles.x), floor(tile / tiles.x)) / tiles, 1.0 / tiles);

	vec3 pos = inPosSize.xyz;
	float size = inPosSize.w * 0.5;
	vec3 vel = inVelRot.xyz;
	int orient = int(pc.params.z + 0.5);
	vec3 viewDir = normalize(pos - cam.camPos.xyz);

	// The quad's two axes, with their lengths.
	vec3 right = cam.camRight.xyz * size;
	vec3 up = cam.camUp.xyz * size;
	float spin = 0.0;	// degrees the quad turns in its own plane
	if (orient == ORIENT_VELOCITY) {
		// the quad's long side follows the motion on screen
		vec3 along = vel - dot(vel, viewDir) * viewDir;
		float speed = length(along);
		if (speed > 1e-4) {
			vec3 axis = along / speed;
			right = normalize(cross(axis, viewDir)) * size;
			up = axis * size * (1.0 + pc.params.x * length(vel));
		} else {
			spin = inVelRot.w;
		}
	} else if (orient == ORIENT_HORIZONTAL) {
		// Flat on the emitter's ground plane: right on +Z and top on +X under
		// the world's up, carried to the emitter's up by the shortest turn,
		// so the heading does not jump as the emitter tilts. Mesh particles
		// lie the same way (fx::meshParticleRotation).
		vec3 n = pc.up.xyz;
		vec4 q = n.y < -0.9999 ? vec4(1.0, 0.0, 0.0, 0.0) : normalize(vec4(n.z, 0.0, -n.x, 1.0 + n.y));
		right = rotate(q, vec3(0.0, 0.0, 1.0)) * size;
		up = rotate(q, vec3(1.0, 0.0, 0.0)) * size;
		spin = inVelRot.w;
	} else if (orient == ORIENT_VERTICAL) {
		// upright, turning about the up axis to face the camera
		vec3 axis = pc.up.xyz;
		vec3 side = cross(axis, viewDir);
		float len = length(side);
		right = (len > 1e-4 ? side / len : cam.camRight.xyz) * size;
		up = axis * size;
	} else {
		spin = inVelRot.w;
	}
	// Turn the axes themselves, so lit sprites get normals that turn with
	// the quad and the light stays put.
	if (spin != 0.0) {
		float a = radians(spin);
		float s = sin(a), co = cos(a);
		vec3 r0 = right;
		right = r0 * co + up * s;
		up = up * co - r0 * s;
	}
	pos += right * c.x + up * c.y;
	vRight = right;
	vUp = up;
	vWorld = pos;
	gl_Position = cam.viewProj * vec4(pos, 1.0);
}
