// Fluid particles as one body of liquid (render/fluid_surface.h), cooked into
// fluid.sfxpkg. In screen space, step by step:
//
//   tiles      which squares of the screen the particles touch: from smooth on,
//              the steps draw each row of them from the first to the last
//   thickness  the particles as soft balls, added up: how much liquid is
//              behind a pixel, and its colour and look on average
//   depth      the same balls, nearest first: where the liquid starts
//   smooth     several blurs of that depth, which melt the balls together
//              and keep a stream apart from the pool behind it
//   soften     a blur of the sums, which draws the outline through the balls
//              at the edge and not around each of them
//   surface    normals from the smoothed depth, and the light on it
//
// A package of its own, since its set 0 is not fx.slang's.
//
// The browser player draws with it too, cooked to WGSL with -DFX_WEB for
// WebGPU (web/src/fluid_renderer.cpp), and with -DFX_GL besides for WebGL 2
// (fluid_renderer_gl.cpp), as GLSL made from that. The maths is in Vulkan's
// clip space, y down, except in WebGL's: there rows count from the bottom, in
// the targets as in the maths, and frame.proj has y the other way round.

import sfx;

struct FluidFrame
{
    float4x4 view;
    float4 proj;     // x, y: scale to clip space; z, w: distance to depth
    float4 size;     // of the targets in pixels, and one over it
    float4 light;    // xyz: towards the light, in the world
    float4 sky;      // rgb: the colour behind the effect; w: 1 with a backdrop
    float4 tiles;    // x, y: how many across and down; z: pixels along a side
#ifdef FX_WEB
    float4 part;     // where the scene is in the backdrop: corner and size, 0..1
#endif
};
[[vk::binding(0, 0)]] ConstantBuffer<FluidFrame> frame;

// WGSL has no combined samplers, and only the backdrop is filtered.
#ifdef FX_WEB
typealias Map = Texture2D<float4>;
[[vk::binding(7, 0)]] SamplerState backdropSampler;
#else
typealias Map = Sampler2D;
#endif
[[vk::binding(1, 0)]] Map depthMap;    // r: distance along the view, 0 for none; g: ball radius
[[vk::binding(2, 0)]] Map colorSum;    // rgb: colour, a: thickness, in balls
[[vk::binding(3, 0)]] Map lookSum;     // x: alpha, y: emissive, z: presence, each times the thickness; w: once softened, the share of liquid around
[[vk::binding(5, 0)]] Map nearest;     // the depth buffer: solids, and the liquid's front
[[vk::binding(4, 0)]] Map backdrop;    // the picture behind the liquid
[[vk::binding(6, 0)]] Map tileMap;     // a texel for each tile: 1 where a ball touches it

struct FluidPush
{
    float4 tint;     // of the track; the blurs: x, y the direction in pixels, z: width in ball radii, w: 1 for the second direction
    float4 ball;     // x: ball radius over sprite size, y: stretch, z: emissive; smooth: x 1 to close the cracks
};
[[vk::push_constant]] ConstantBuffer<FluidPush> pc;

// ---------------------------------------------------------------- the balls

struct BallIn
{
    float4 posSize : PARTICLE0;
    float4 color : PARTICLE1;
    float4 velRot : PARTICLE2;
    float4 extra : PARTICLE3;    // y: erosion
};
struct BallOut
{
    float4 pos : SV_Position;
    float2 at : TEXCOORD0;       // -1..1 across the ball
    nointerpolation float4 color : COLOR0;
    nointerpolation float4 look : COLOR1;       // x: distance of the centre, y: radius, z: presence
};

static const float2 corners[6] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1) };

// Where a ball's square stands, for the view.
struct Placed
{
    float3 centre;
    float r;
    float2 across, along;    // half its sides
    float alpha, presence;
    bool dead() { return r <= 0.0 || presence <= 0.0; }
};

Placed place(BallIn i)
{
    Placed b;
    b.centre = mul(frame.view, float4(i.posSize.xyz, 1.0)).xyz;
    float3 vel = mul(frame.view, float4(i.velRot.xyz, 0.0)).xyz;
    b.r = i.posSize.w * pc.ball.x;
    // a fast ball is drawn out along its way, as the sprites are
    float speed = length(vel.xy);
    float2 along = speed > 1e-4 ? vel.xy / speed : float2(0.0, 1.0);
    b.across = float2(along.y, -along.x) * b.r;
    b.along = along * (b.r * (1.0 + pc.ball.y * speed));
    b.alpha = i.color.a * (1.0 - i.extra.y);
    // Clear water has little alpha and is there all the same: only the last
    // of it, and the track's own fade, take the surface away.
    b.presence = smoothstep(0.0, 0.1, b.alpha) * pc.tint.a;
    return b;
}

static const float4 outside = float4(0.0, 0.0, -1.0, 1.0);

// From Vulkan's clip space to the device's: WebGPU's has y up, WebGL's depth
// runs from -w to w.
float4 toDevice(float4 p)
{
#if defined(FX_GL)
    p.z = 2.0 * p.z - p.w;
#elif defined(FX_WEB)
    p.y = -p.y;
#endif
    return p;
}

[shader("vertex")]
[Pass("thickness")]
[Pass("depth")]
BallOut ballVS(BallIn i, uint vertex : SV_VulkanVertexID)
{
    float2 c = corners[vertex];
    Placed b = place(i);
    BallOut o;
    o.at = c;
    o.color = float4(i.color.rgb * pc.tint.rgb, b.alpha);
    o.look = float4(-b.centre.z, b.r, b.presence, 0.0);
    float2 p = b.centre.xy + b.across * c.x + b.along * c.y;
    float d = -b.centre.z;
    o.pos = b.dead() ? outside : toDevice(float4(p * frame.proj.xy, frame.proj.w - frame.proj.z * d, d));
    return o;
}

// Every tile the ball's square touches: the box around it, and half a tile
// more on each side, so that it holds the middle of all of them.
[shader("vertex")]
[Pass("tiles")]
float4 tileVS(BallIn i, uint vertex : SV_VulkanVertexID) : SV_Position
{
    Placed b = place(i);
    float d = -b.centre.z;
    if (b.dead() || d <= 0.0) return outside;
    float2 c = corners[vertex];
    // abs: the projection turns the picture over, and c has to point outwards on the map
    float2 side = (abs(b.across) + abs(b.along)) * abs(frame.proj.xy);
    float2 ndc = clamp((b.centre.xy * frame.proj.xy + side * c) / d, -2.0, 2.0);
    float2 tile = (ndc * 0.5 + 0.5) * frame.size.xy / frame.tiles.z + c * 0.51;
    return toDevice(float4(tile / frame.tiles.xy * 2.0 - 1.0, (frame.proj.w - frame.proj.z * d) / d, 1.0));
}

[shader("fragment")]
[Pass("tiles")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.Off, false)]
[Cull(CullMode.None)]
float4 tileFS() : SV_Target { return float4(1.0); }

struct ThicknessOut
{
    float4 color : SV_Target0;
    float4 look : SV_Target1;
};

[shader("fragment")]
[Pass("thickness")]
[Blend(BlendPreset.Additive)]
[Depth(DepthTest.LessEqual, false)]
[Cull(CullMode.None)]
ThicknessOut thicknessFS(BallOut i)
{
    float d2 = dot(i.at, i.at);
    if (d2 >= 1.0) discard;
    float through = 1.0 - d2;    // a ball's is the root of this; without its steep edge the sum is smooth
    ThicknessOut o;
    o.color = float4(i.color.rgb, 1.0) * through;
    o.look = float4(i.color.a, pc.ball.z, i.look.z, 0.0) * through;
    return o;
}

struct DepthOut
{
    float2 depth : SV_Target;
    float z : SV_Depth;
};

[shader("fragment")]
[Pass("depth")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.LessEqual, true)]
[Cull(CullMode.None)]
DepthOut depthFS(BallOut i)
{
    float d2 = dot(i.at, i.at);
    if (d2 >= 1.0 || i.look.z < 0.05) discard;
    float d = i.look.x - i.look.y * sqrt(1.0 - d2);
    DepthOut o;
    o.depth = float2(d, i.look.y);
    o.z = saturate(frame.proj.w / max(d, 1e-4) - frame.proj.z);
    return o;
}

// ---------------------------------------------------------------- over the rows with liquid

struct ScreenOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
[Pass("smooth")]
[Pass("soften")]
[Pass("surface")]
ScreenOut screenVS(uint vertex : SV_VulkanVertexID)
{
    int row = int(vertex / 6), end = int(frame.tiles.x);
    float2 c = corners[vertex % 6];
    int x = c.x < 0.0 ? 0 : end - 1, step = c.x < 0.0 ? 1 : -1;
    while (x >= 0 && x < end && tileMap.Load(int3(x, row, 0)).x < 0.5) x += step;
    ScreenOut o;
    // the last tiles reach past the picture
    o.uv = min((float2(x, row) + c * 0.5 + 0.5) * frame.tiles.z, frame.size.xy) * frame.size.zw;
    o.pos = x >= 0 && x < end ? toDevice(float4(o.uv * 2.0 - 1.0, 0.0, 1.0)) : outside;
    return o;
}

float2 depthAt(int2 p)
{
    if (any(p < int2(0)) || any(p >= int2(frame.size.xy))) return float2(0.0);
    return depthMap.Load(int3(p, 0)).xy;
}

static const int kTaps = 20;             // on either side
static const float kMaxPixels = 60.0;    // the widest blur

// The wide blurs stop at every edge, and where two bodies melt into one that
// leaves cracks a pixel or two wide: this closes them.
float2 closeCracks(int2 p, float2 here)
{
    float range = max(here.y * 2.5, 1e-4);
    float sum = here.x, weight = 1.0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x) {
            float d = depthAt(p + int2(x, y)).x;
            if ((x == 0 && y == 0) || d <= 0.0 || depthAt(p - int2(x, y)).x <= 0.0 || abs(d - here.x) > range) continue;
            float w = exp(-0.25 * float(x * x + y * y));
            sum += d * w;
            weight += w;
        }
    return float2(sum / weight, here.y);
}

// One direction of a blur that keeps to the body of liquid it starts on
// (after Truong and Yuksel's narrow-range filter): what lies nearer is
// another body and does not count, and what lies further counts as a little
// further, so an edge rounds off and does not sink into the background.
[shader("fragment")]
[Pass("smooth")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.Off, false)]
[Cull(CullMode.None)]
float2 smoothFS(ScreenOut i) : SV_Target
{
    int2 p = int2(i.uv * frame.size.xy);
    float2 here = depthAt(p);
    if (here.x <= 0.0) return float2(0.0);
    if (pc.ball.x > 0.5) return closeCracks(p, here);
    float sigma = here.y * pc.tint.z;
    float pixels = min(sigma * abs(frame.proj.y) * 0.5 * frame.size.y / here.x, kMaxPixels * 0.5);
    pixels = max(pixels, 1.2);    // or the steps of the taps before stay
    float reach = pixels * 2.0;
    float stride = max(reach / float(kTaps), 1.0);
    float range = max(here.y * 5.0, 1e-4);
    float sum = here.x, weight = 1.0;
    float2 dir = pc.tint.xy;
    for (int k = 1; k <= kTaps; ++k) {
        float at = floor(float(k) * stride + 0.5);
        if (at > reach + 0.5) break;
        float w = exp(-0.5 * at * at / (pixels * pixels));
        float a = depthAt(p + int2(dir * at)).x, b = depthAt(p - int2(dir * at)).x;
        // Both sides or neither: one alone would tilt the surface at its edge.
        if (a <= 0.0 || b <= 0.0 || a < here.x - range || b < here.x - range) continue;
        sum += (min(a, here.x + range) + min(b, here.x + range)) * w;
        weight += 2.0 * w;
    }
    return float2(sum / weight, here.y);
}

// One direction of a plain blur of both sums. Where a solid stands in front
// nothing was summed, though there may be liquid: such pixels do not count,
// or the liquid would thin out along the solid's outline.
[shader("fragment")]
[Pass("soften")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.Off, false)]
[Cull(CullMode.None)]
ThicknessOut softenFS(ScreenOut i)
{
    int2 p = int2(i.uv * frame.size.xy);
    ThicknessOut o;
    o.color = colorSum.Load(int3(p, 0));
    o.look = lookSum.Load(int3(p, 0));
    float2 here = depthMap.Load(int3(p, 0)).xy;
    if (here.x <= 0.0 || o.color.a <= 1e-3) return o;
    bool second = pc.tint.w > 0.5;
    if (!second) o.look.w = 1.0;
    float pixels = min(here.y * pc.tint.z * abs(frame.proj.y) * 0.5 * frame.size.y / here.x, 24.0);
    int2 dir = int2(pc.tint.xy);
    int count = 8;
    float stride = max(pixels * 2.0 / float(count), 1.0);
    float weight = 1.0;
    for (int k = -count; k <= count; ++k) {
        if (k == 0) continue;
        int at = int(floor(float(k) * stride + 0.5));
        int2 q = p + dir * at;
        if (any(q < int2(0)) || any(q >= int2(frame.size.xy))) continue;
        float4 c = colorSum.Load(int3(q, 0));
        if (c.a <= 0.0) {
            float solid = frame.proj.w / max(nearest.Load(int3(q, 0)).x + frame.proj.z, 1e-6);
            if (solid < here.x) continue;
        }
        float w = exp(-0.5 * float(at * at) / (pixels * pixels));
        o.color += c * w;
        float4 l = lookSum.Load(int3(q, 0));
        if (!second) l.w = c.a > 0.0 ? 1.0 : 0.0;
        o.look += l * w;
        weight += w;
    }
    o.color /= weight;
    o.look /= weight;
    return o;
}

float3 viewAt(int2 p, float d)
{
    float2 ndc = (float2(p) + 0.5) * frame.size.zw * 2.0 - 1.0;
    return float3(ndc / frame.proj.xy, -1.0) * d;
}

// The step to a neighbour, on the side where the surface goes on.
float3 slope(int2 p, float3 here, int2 step, float range)
{
    float a = depthAt(p + step).x, b = depthAt(p - step).x;
    bool hasA = a > 0.0 && abs(a + here.z) < range, hasB = b > 0.0 && abs(b + here.z) < range;
    if (hasA && hasB) return viewAt(p + step, a) - viewAt(p - step, b);
    if (hasA) return viewAt(p + step, a) - here;
    if (hasB) return here - viewAt(p - step, b);
    return viewAt(p + step, -here.z) - here;
}

float3 toLinear(float3 c) { return pow(max(c, float3(0.0)), float3(2.2)); }
float3 toDisplay(float3 c) { return pow(max(c, float3(0.0)), float3(1.0 / 2.2)); }

// What the liquid mirrors: a dim room, lighter above, with a wide soft lamp
// where the light comes from.
float3 mirrored(float3 r)
{
    float3 room = toLinear(frame.sky.rgb);
    float3 above = room * 1.5 + float3(0.34, 0.42, 0.52);
    float3 below = room * 0.5 + float3(0.015, 0.018, 0.022);
    float3 c = lerp(below, above, smoothstep(-0.25, 0.85, r.y));
    float lamp = smoothstep(0.80, 0.95, dot(r, frame.light.xyz));
    return c + float3(1.5, 1.45, 1.35) * lamp;
}

// The picture behind the liquid, in linear light.
float3 behindAt(float2 uv)
{
#ifdef FX_WEB
    // half a pixel inside the scene's part: the editor's panels are around it
    uv = clamp(uv, frame.size.zw * 0.5, 1.0 - frame.size.zw * 0.5);
    return toLinear(backdrop.SampleLevel(backdropSampler, frame.part.xy + uv * frame.part.zw, 0.0).rgb);
#else
    return toLinear(backdrop.SampleLevel(uv, 0.0).rgb);
#endif
}

struct SurfaceOut
{
    float4 color : SV_Target;
    float z : SV_Depth;
};

[shader("fragment")]
[Pass("surface")]
[Blend(BlendPreset.Premultiplied)]
[Depth(DepthTest.LessEqual, false)]
[Cull(CullMode.None)]
SurfaceOut surfaceFS(ScreenOut i)
{
    int2 p = int2(i.uv * frame.size.xy);
    float2 here = depthAt(p);
    float4 color = colorSum.Load(int3(p, 0));
    float4 look = lookSum.Load(int3(p, 0));
    // The outline runs where liquid is two thirds of what is around: a
    // little inside the balls, which are drawn as much too large.
    float inside = saturate((look.w - 0.64) / max(fwidth(look.w), 1e-3) + 0.5);
    if (here.x <= 0.0 || color.a <= 1e-3 || inside <= 0.0) discard;
    look /= color.a;
    float thick = color.a;
    float radius = max(here.y, 1e-5);

    float3 at = viewAt(p, here.x);
    float range = radius * 4.0;
    float3 n = normalize(cross(slope(p, at, int2(1, 0), range), slope(p, at, int2(0, 1), range)));
    if (n.z < 0.0) n = -n;
    float3 v = normalize(-at);
    // to the world, where the light and the room are
    float3 worldN = mul(transpose((float3x3)frame.view), n);
    float3 worldV = mul(transpose((float3x3)frame.view), v);
    float3 l = frame.light.xyz;

    float3 base = toLinear(color.rgb / color.a);
    // As many layers of its colour as there are balls: alpha 1 is paint or
    // lava, a low one clear water.
    float murk = 1.0 - pow(1.0 - min(look.x, 0.995), thick * 0.3);
    // not -(1.0 - base): Slang drops those brackets in WGSL
    float3 tint = exp((base - 1.0) * thick * 0.18);

    float diffuse = saturate(dot(worldN, l) * 0.75 + 0.25);
    float3 body = base * (0.30 + 0.25 * (0.5 + 0.5 * worldN.y) + 0.95 * diffuse) + base * look.y;

    float fresnel = 0.04 + 0.96 * pow(1.0 - saturate(dot(n, v)), 4.0);
    float3 mirror = mirrored(reflect(-worldV, worldN));
    float shine = pow(saturate(dot(worldN, normalize(l + worldV))), 240.0) * 2.5;

    float edge = inside * saturate(look.z);
    SurfaceOut o;
    if (frame.sky.w > 0.5) {
        // Bent by the surface: what is seen moves against its slope, further
        // through deep liquid.
        float bend = radius * min(thick, 5.0) * 0.9 * frame.proj.x * 0.5 / here.x;
#ifdef FX_GL  // the picture's y goes up, as n's does
        float2 uv = i.uv - float2(n.x, n.y * frame.size.x * frame.size.w) * bend;
#else
        float2 uv = i.uv + float2(-n.x, n.y * frame.size.x * frame.size.w) * bend;
#endif
        // something in front of the liquid is not behind it
        if (depthAt(int2(uv * frame.size.xy)).x <= 0.0) uv = i.uv;
        float3 behind = behindAt(uv) * tint;
        float3 c = lerp(lerp(behind, body, murk), mirror, fresnel) + shine;
        o.color = float4(toDisplay(c) * edge, edge);
    } else {
        // Without the picture behind it: one alpha for the light that passes.
        float cover = 1.0 - (1.0 - murk) * (1.0 - fresnel) * dot(tint, float3(0.3333));
        float3 c = lerp(body * murk, mirror, fresnel) + shine;
        o.color = float4(toDisplay(c / max(cover, 1e-3)) * cover, cover) * edge;
    }
    // Smoothing may push the surface a little into what it lies on.
    float front = max(here.x - radius, 1e-4);
    o.z = saturate(frame.proj.w / front - frame.proj.z);
    return o;
}
