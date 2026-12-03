#version 450
// Copies an image that already holds display colours (sRGB bytes read through
// a UNORM view) into the window.
layout(set = 0, binding = 0) uniform sampler2D image;
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;

void main()
{
	outColor = vec4(texture(image, vUV).rgb, 1.0);
}
