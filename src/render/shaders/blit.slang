// The vsd backend's blit, cooked into blit.sfxpkg: copies an image that
// already holds display colours (sRGB bytes read through a UNORM view) into
// the window. A package of its own, since its set 0 is not fx.slang's.

import sfx;

[[vk::binding(0, 0)]] Sampler2D image;

struct BlitOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

// One triangle over the viewport; uv 0..1 across it.
[shader("vertex")]
[Pass("blit")]
BlitOut blitVS(uint vertex : SV_VulkanVertexID)
{
    float2 p = float2((vertex << 1) & 2, vertex & 2);
    BlitOut o;
    o.uv = p;
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

[shader("fragment")]
[Pass("blit")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.Off, false)]
[Cull(CullMode.None)]
float4 blitFS(BlitOut i) : SV_Target
{
    return float4(image.Sample(i.uv).rgb, 1.0);
}
