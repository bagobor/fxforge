// Shadow casters for another renderer's cube shadow maps (the vsd-render
// backend): each draw writes, for its view (light v / 6, cube face v % 6), the
// distance from the light over the light's far plane. MULTIVIEW builds take the
// view from gl_ViewIndex, one pass covering every face; the others are drawn
// once per face, with the view pushed.

const int kShadowLights = 8;
layout(set = 0, binding = 2) uniform Shadow {
	mat4 faceViewProj[kShadowLights * 6];
	vec4 lightPos[kShadowLights];	// xyz: position, w: the far plane
} shadow;
