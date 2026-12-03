#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

layout(set = 1, binding = 0) uniform sampler2D tex;

PARTICLE_BATCH;

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec4 vTile;
layout(location = 3) in float vErosion;
layout(location = 4) in vec3 vRight;
layout(location = 5) in vec3 vUp;
layout(location = 6) in vec3 vWorld;
layout(location = 0) out vec4 outColor;

void main()
{
	int mode = int(pc.params.y + 0.5);
	int shading = int(pc.params.w + 0.5);
	// Half a texel in from the tile's edge, so tiles do not bleed.
	vec2 inset = 0.5 / (vec2(textureSize(tex, 0)) * vTile.zw);
	vec2 uv = pc.atlas.x * pc.atlas.y > 1.5 ? clamp(vUV, inset, 1.0 - inset) : vUV;
	vec4 t = texture(tex, vTile.xy + uv * vTile.zw);
	float textureAlpha = t.a;
	float erosion = eroded(t.a, vErosion, pc.atlas.z);
	t.a *= erosion;
	vec4 c = t * vColor;

	if (shading != SHADING_UNLIT) {
		// Light the sprite as the half of a ball that faces the camera.
		vec2 p = vec2(vUV.x, 1.0 - vUV.y) * 2.0 - 1.0;
		float z = sqrt(max(1.0 - dot(p, p), 0.0));
		vec3 v = normalize(cam.camPos.xyz - vWorld);
		vec3 right = normalize(vRight), up = normalize(vUp);
		vec3 face = normalize(cross(right, up));
		if (dot(face, v) < 0.0) face = -face;
		vec3 n = normalize(right * p.x + up * p.y + face * z);
		if (shading == SHADING_LIT) {
			c.rgb = shade(c.rgb, n, v, 0.0) + c.rgb * pc.up.w;
		} else {
			// A glassy ball: bright at the silhouette, nearly clear in the
			// middle. The outline is the ball's, so a soft texture still
			// gives a crisp rim; the texture tints it and fills the middle.
			float rim = pow(1.0 - max(dot(n, v), 0.0), 1.2);
			float ball = 1.0 - smoothstep(0.94, 1.0, length(p));
			c.rgb *= 1.0 + pc.up.w;
			c.a = vColor.a * erosion * ball * mix(0.12 * textureAlpha, 1.0, rim);
		}
	}
	if (mode == BLEND_CUTOUT ? c.a < kCutoutAlpha : c.a <= 0.002) discard;
	c.rgb = plainColor(c.rgb, c.a, mode);
	outColor = blendOutput(c, mode);
}
