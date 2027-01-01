// The passes of the browser player, cooked to WGSL into fx_web.sfxpkg for its
// WebGPU backend (web/src/scene_renderer.cpp) and, with FX_GL, on to GLSL for
// its WebGL 2 one (scene_renderer_gl.cpp): fx.slang's, and what the browser
// draws itself because vsd-render does not run there.
//
//   body    the solid meshes, lit as vsd-render lights them
//   solid   a mesh's depth alone, for the pass that measures the liquid
//   fill    the background behind a scene that has a part of the page
//
// Clip space is y-up here: the renderer's matrices see to that.

#ifndef FX_WEB
#define FX_WEB
#endif
#include "fx.slang"

// ---------------------------------------------------------------- body
//
// vsd-render's lighting: one point light with its falloff, GGX at roughness
// 0.55, a two-tone ambient, distance fog. Then its Reinhard tonemap and the
// sRGB encode its swapchain does. The colour push is the linear albedo (base
// colour times the linear tint).

static const float kPi = 3.14159265;
static const float kRoughness = 0.55;

float3 fresnel(float cosTheta, float3 f0)
{
    return f0 + (1.0 - f0) * pow(saturate(1.0 - cosTheta), 5.0);
}

float3 environment(float3 d)
{
    float t = saturate(d.y * 0.5 + 0.5);
    return lerp(cam.fog.rgb * 1.5, cam.ambient.rgb, t) * cam.ambient.w;
}

float3 srgbEncode(float3 c)
{
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, float3(1.0 / 2.4)) - 0.055;
    return select(c <= float3(0.0031308), lo, hi);
}

[shader("vertex")]
[Pass("body")]
MeshOut bodyVS(MeshIn i) { return skinnedMesh(i); }

[shader("fragment")]
[Pass("body")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.LessEqual, true)]
[Cull(CullMode.None)]
float4 bodyFS(MeshOut i) : SV_Target
{
    float3 albedo = (baseTex.Sample(i.uv) * meshColor()).rgb;
    float3 n = normalize(i.normal);
    float3 toEye = cam.camPos.xyz - i.world;
    float3 v = normalize(toEye);
    if (dot(n, v) < 0.0) n = -n;  // double-sided
    float ndotv = max(dot(n, v), 1e-4);
    float3 f0 = float3(0.04);

    float3 toLight = cam.lightPos.xyz - i.world;
    float dist = length(toLight);
    float3 l = toLight / max(dist, 1e-4);
    float3 h = normalize(l + v);
    float ndotl = max(dot(n, l), 0.0);
    float ndoth = max(dot(n, h), 0.0);
    float vdoth = max(dot(v, h), 0.0);
    float atten = cam.lightPos.w / (1.0 + 0.014 * dist + 0.0007 * dist * dist);

    float a2 = kRoughness * kRoughness * kRoughness * kRoughness;
    float dd = ndoth * ndoth * (a2 - 1.0) + 1.0;
    float D = a2 / (kPi * dd * dd);
    float k = (kRoughness + 1.0) * (kRoughness + 1.0) / 8.0;
    float G = (ndotv / (ndotv * (1.0 - k) + k)) * (ndotl / (ndotl * (1.0 - k) + k));
    float3 F = fresnel(vdoth, f0);
    float3 specular = (D * G * F) / max(4.0 * ndotv * ndotl, 1e-4);
    float3 direct = ((1.0 - F) * albedo / kPi + specular) * cam.lightColor.rgb * atten * ndotl;

    float3 ambient = environment(n) * albedo
        + environment(reflect(-v, n)) * fresnel(ndotv, f0) * (1.0 - kRoughness * 0.7);
    float3 color = lerp(ambient + direct, cam.fog.rgb, saturate(1.0 - exp(-cam.fog.w * length(toEye))));
    color = color / (color + float3(1.0));
    // The effect's lights go on top in display colours, over a screen blend, as
    // the desktop's light pass adds them.
    float3 shown = srgbEncode(color);
    float3 added = belowOne(srgbEncode(albedo) * lightsOn(i.world, n, 0.0));
    return float4(shown + added * (1.0 - shown), 1.0);
}

// ---------------------------------------------------------------- solid

[shader("vertex")]
[Pass("solid")]
MeshOut solidVS(MeshIn i) { return skinnedMesh(i); }

[shader("fragment")]
[Pass("solid")]
[Depth(DepthTest.LessEqual, true)]
[Cull(CullMode.None)]
void solidFS(MeshOut i)
{
    float alpha = baseTex.Sample(i.uv).a * meshColor().a;
    if (meshInfo().y == BLEND_CUTOUT && alpha < kCutoutAlpha) discard;
}

// ---------------------------------------------------------------- fill

[shader("vertex")]
[Pass("fill")]
float4 fillVS(uint vertex : SV_VulkanVertexID) : SV_Position
{
    // one triangle over the viewport, at the far plane
    return float4(vertex == 1 ? 3.0 : -1.0, vertex == 2 ? 3.0 : -1.0, 1.0, 1.0);
}

[shader("fragment")]
[Pass("fill")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.Always, false)]
[Cull(CullMode.None)]
float4 fillFS() : SV_Target
{
    return pc.v[0];
}
