// The vsd backend's blit, cooked into blit.sfxpkg: copies an image that
// already holds display colours (sRGB bytes read through a UNORM view) into
// the window, plainly ("blit") or smoothing jagged edges with FXAA
// ("blit_fxaa", ViewportFrame::fxaa). A package of its own, since its set 0
// is not fx.slang's.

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
[Pass("blit_fxaa")]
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

// FXAA in the manner of Timothy Lottes' console version: find the edge's
// direction from the corners' lumas, blend along it, and keep the wider blend
// only when it stays within the neighbourhood's range. The image holds display
// (gamma) values, which is what the luma test wants.
static const float kSpanMax = 8.0;
static const float kReduceMul = 1.0 / 8.0;
static const float kReduceMin = 1.0 / 128.0;

float luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }

float3 at(float2 uv) { return image.SampleLevel(uv, 0.0).rgb; }

[shader("fragment")]
[Pass("blit_fxaa")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.Off, false)]
[Cull(CullMode.None)]
float4 fxaaFS(BlitOut i) : SV_Target
{
    uint w, h;
    image.GetDimensions(w, h);
    float2 px = 1.0 / float2(w, h);
    float3 m = at(i.uv);
    float lNW = luma(at(i.uv + float2(-1.0, -1.0) * px));
    float lNE = luma(at(i.uv + float2(1.0, -1.0) * px));
    float lSW = luma(at(i.uv + float2(-1.0, 1.0) * px));
    float lSE = luma(at(i.uv + float2(1.0, 1.0) * px));
    float lM = luma(m);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));

    float2 dir = float2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));
    float reduce = max((lNW + lNE + lSW + lSE) * 0.25 * kReduceMul, kReduceMin);
    float scale = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * scale, -kSpanMax, kSpanMax) * px;

    float3 a = 0.5 * (at(i.uv + dir * (1.0 / 3.0 - 0.5)) + at(i.uv + dir * (2.0 / 3.0 - 0.5)));
    float3 b = a * 0.5 + 0.25 * (at(i.uv - dir * 0.5) + at(i.uv + dir * 0.5));
    float lB = luma(b);
    return float4((lB < lMin || lB > lMax) ? a : b, 1.0);
}
