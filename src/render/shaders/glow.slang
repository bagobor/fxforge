// The glow around bright effects (render/glow_view.h), cooked into
// glow.sfxpkg. The effect is drawn into a picture of 16-bit floats, in display
// colours that may pass 1. Then, step by step:
//
//   under      a finished picture, laid down first for the effect to draw on
//   bright     what passes the threshold, at half the size
//   down       half the size again, for each level
//   up         a level spread over the next finer one, from the coarsest on:
//              the finest ends up as the average of all of them
//   composite  the scene and its glow, with everything brought below 1
//
// A package of its own, since its set 0 is not fx.slang's.
//
// The browser player draws with it too, cooked to WGSL with -DFX_WEB for
// WebGPU and turned into GLSL for WebGL 2. Pictures are read where the pixel
// stands in its target, so rows may count from either end.

import sfx;

// WGSL has no combined samplers.
#ifdef FX_WEB
[[vk::binding(0, 0)]] Texture2D<float4> image;
[[vk::binding(1, 0)]] Texture2D<float4> glow;
[[vk::binding(2, 0)]] SamplerState smoothSampler;
float3 imageAt(float2 uv) { return image.SampleLevel(smoothSampler, uv, 0.0).rgb; }
float3 glowAt(float2 uv) { return glow.SampleLevel(smoothSampler, uv, 0.0).rgb; }
#else
[[vk::binding(0, 0)]] Sampler2D image;   // the step before; composite: the scene
[[vk::binding(1, 0)]] Sampler2D glow;    // composite: the finest level
float3 imageAt(float2 uv) { return image.SampleLevel(uv, 0.0).rgb; }
float3 glowAt(float2 uv) { return glow.SampleLevel(uv, 0.0).rgb; }
#endif

struct GlowPush
{
    float4 area;     // of the target drawn to, in pixels: corner and size
    float4 params;   // bright: x threshold, y half its soft edge; up: x the coarser levels' share; composite: x strength
};
[[vk::push_constant]] ConstantBuffer<GlowPush> pc;

float2 uvAt(float4 pos) { return (pos.xy - pc.area.xy) / pc.area.zw; }

float2 texel()
{
    uint w, h;
    image.GetDimensions(w, h);
    return 1.0 / float2(w, h);
}

float peakOf(float3 c) { return max(c.r, max(c.g, c.b)); }

// Floats can hold what a picture must not: nothing below 0, and one broken
// pixel would fill the screen from here on.
static const float kMost = 64.0;
float3 sane(float3 c)
{
    return float3(c.r > 0.0 ? min(c.r, kMost) : 0.0, c.g > 0.0 ? min(c.g, kMost) : 0.0, c.b > 0.0 ? min(c.b, kMost) : 0.0);
}

// One triangle over the viewport.
[shader("vertex")]
[Pass("under")]
[Pass("bright")]
[Pass("down")]
[Pass("up")]
[Pass("composite")]
float4 glowVS(uint vertex : SV_VulkanVertexID) : SV_Position
{
    return float4(vertex == 1 ? 3.0 : -1.0, vertex == 2 ? 3.0 : -1.0, 0.0, 1.0);
}

[shader("fragment")]
[Pass("under")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.Off, false)]
[Cull(CullMode.None)]
float4 underFS(float4 pos : SV_Position) : SV_Target
{
    return float4(imageAt(uvAt(pos)), 1.0);
}

// What is brighter than the threshold, from none of it below the soft edge.
float3 bright(float2 uv)
{
    float3 c = sane(imageAt(uv));
    float peak = peakOf(c);
    float knee = max(pc.params.y, 1e-4);
    float soft = clamp(peak - pc.params.x + knee, 0.0, 2.0 * knee);
    return c * (max(soft * soft / (4.0 * knee), peak - pc.params.x) / max(peak, 1e-4));
}

// A lone bright pixel counts for less, or it would flicker as it moves.
float4 weighed(float3 c, float weight)
{
    float w = weight / (1.0 + peakOf(c));
    return float4(c * w, w);
}

// Both ways to half the size take 13 samples, as five squares of four that
// overlap: the middle one counts half, so that no block shows.
[shader("fragment")]
[Pass("bright")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.Off, false)]
[Cull(CullMode.None)]
float4 brightFS(float4 pos : SV_Position) : SV_Target
{
    float2 uv = uvAt(pos), t = texel();
    float3 a = bright(uv + float2(-2.0, -2.0) * t), b = bright(uv + float2(0.0, -2.0) * t), c = bright(uv + float2(2.0, -2.0) * t);
    float3 d = bright(uv + float2(-2.0, 0.0) * t), e = bright(uv), f = bright(uv + float2(2.0, 0.0) * t);
    float3 g = bright(uv + float2(-2.0, 2.0) * t), h = bright(uv + float2(0.0, 2.0) * t), i = bright(uv + float2(2.0, 2.0) * t);
    float3 j = bright(uv + float2(-1.0, -1.0) * t), k = bright(uv + float2(1.0, -1.0) * t);
    float3 l = bright(uv + float2(-1.0, 1.0) * t), m = bright(uv + float2(1.0, 1.0) * t);
    float4 sum = weighed((j + k + l + m) * 0.25, 0.5) + weighed((a + b + d + e) * 0.25, 0.125)
        + weighed((b + c + e + f) * 0.25, 0.125) + weighed((d + e + g + h) * 0.25, 0.125) + weighed((e + f + h + i) * 0.25, 0.125);
    return float4(sum.rgb / sum.a, 1.0);
}

[shader("fragment")]
[Pass("down")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.Off, false)]
[Cull(CullMode.None)]
float4 downFS(float4 pos : SV_Position) : SV_Target
{
    float2 uv = uvAt(pos), t = texel();
    float3 corners = imageAt(uv + float2(-2.0, -2.0) * t) + imageAt(uv + float2(2.0, -2.0) * t)
        + imageAt(uv + float2(-2.0, 2.0) * t) + imageAt(uv + float2(2.0, 2.0) * t);
    float3 sides = imageAt(uv + float2(0.0, -2.0) * t) + imageAt(uv + float2(-2.0, 0.0) * t)
        + imageAt(uv + float2(2.0, 0.0) * t) + imageAt(uv + float2(0.0, 2.0) * t);
    float3 inner = imageAt(uv + float2(-1.0, -1.0) * t) + imageAt(uv + float2(1.0, -1.0) * t)
        + imageAt(uv + float2(-1.0, 1.0) * t) + imageAt(uv + float2(1.0, 1.0) * t);
    return float4(imageAt(uv) * 0.125 + corners * 0.03125 + sides * 0.0625 + inner * 0.125, 1.0);
}

[shader("fragment")]
[Pass("up")]
[Blend(BlendPreset.Alpha)]
[Depth(DepthTest.Off, false)]
[Cull(CullMode.None)]
float4 upFS(float4 pos : SV_Position) : SV_Target
{
    float2 uv = uvAt(pos), t = texel();
    float3 corners = imageAt(uv + float2(-1.0, -1.0) * t) + imageAt(uv + float2(1.0, -1.0) * t)
        + imageAt(uv + float2(-1.0, 1.0) * t) + imageAt(uv + float2(1.0, 1.0) * t);
    float3 sides = imageAt(uv + float2(0.0, -1.0) * t) + imageAt(uv + float2(-1.0, 0.0) * t)
        + imageAt(uv + float2(1.0, 0.0) * t) + imageAt(uv + float2(0.0, 1.0) * t);
    return float4(imageAt(uv) * 0.25 + sides * 0.125 + corners * 0.0625, pc.params.x);
}

// The picture clips as it does without a glow, a channel at a time: fire goes
// from orange over yellow to white. The glow then fills what room is left, so
// it only adds to the picture and never clips by itself.
float3 shown(float3 c, float3 light)
{
    c = saturate(c);
    return c + (1.0 - c) * (1.0 - exp(-light));
}

[shader("fragment")]
[Pass("composite")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.Off, false)]
[Cull(CullMode.None)]
float4 compositeFS(float4 pos : SV_Position) : SV_Target
{
    float2 uv = uvAt(pos);
    float3 light = glowAt(uv) * pc.params.x;
    float3 c = shown(sane(imageAt(uv)), light);
    // 8 bits show steps in a wide faint glow: half a step of noise hides them
    if (peakOf(light) > 0.001)
        c += (frac(52.9829189 * frac(dot(pos.xy, float2(0.06711056, 0.00583715)))) - 0.5) / 255.0;
    return float4(c, 1.0);
}
