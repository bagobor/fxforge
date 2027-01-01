// Every pass Renderer3D draws, cooked by sfxc into fx.sfxpkg (and, with
// -DFX_NO_MULTIVIEW, fx_single.sfxpkg for devices without multiview: naming
// SV_ViewID makes the module declare the MultiView capability).
//
//   line                 gizmo and grid lines; with an override, the
//                        depth-only ground square
//   mesh                 glTF meshes, skinned on the GPU, in every blend mode,
//                        opaque or depth only (the blend comes from the
//                        renderer, as an override)
//   light                what the effect's lights add to the meshes and the
//                        ground another renderer drew
//   particle             sprites: two triangles per instance
//   ribbon               a strip between a trail's points: two triangles per
//                        instance, which reads its point and the next
//   decal                a mesh (or the ground square) drawn again, showing a
//                        texture projected from a box; an instance per decal
//   particleMesh         a model drawn once per particle
//   meshShadow           meshes into another renderer's cube shadow maps, one
//   particleMeshShadow   face per draw (the view pushed); *MV: every face in
//   meshShadowMV         one multiview draw
//   particleMeshShadowMV
//
// The browser player draws with these passes too: fx_web.slang includes this
// file with FX_WEB defined and adds its own. FX_GL besides makes the variant
// WebGL 2 can run, which has no storage buffers.
//
// Matrices are column-major (sfxc -matrix-layout-column-major), as glm
// writes them. The descriptor sets are the renderer's: set 0 per frame, set 1
// a texture per draw, set 2 a decal's surface maps.

import sfx;

// ---------------------------------------------------------------- resources

static const int kMaxLights = 16;  // as fx::kMaxLights
struct CameraData
{
    float4x4 viewProj;
    float4 camPos;      // xyz
    float4 camRight;    // xyz
    float4 camUp;       // xyz
    float4 lightDir;    // xyz: towards the light
    float4 sky;         // rgb: the display colour behind the effect, for what decals mirror; w: 1 when the target keeps what passes 1
#ifdef FX_WEB
    // what fx_web.slang's body pass lights with, as vsd-render's globals
    float4 lightPos;    // xyz, w: intensity
    float4 lightColor;  // rgb, linear
    float4 ambient;     // rgb: from above, w: intensity
    float4 fog;         // rgb, w: density
#endif
    // The effect's light tracks, for what is lit. Three vectors each: position
    // and range; display colour and the cosine where a spot's edge starts;
    // direction and the cosine where it ends (a point light: below -1). The
    // direction is as long as an effect's metre is in the world.
    float4 lightCount;  // x
    float4 lights[kMaxLights * 3];
};
[[vk::binding(0, 0)]] ConstantBuffer<CameraData> cam;
#ifdef FX_GL
// a matrix is four texels, its columns; GlSceneRenderer lays 256 of them in a row
[[vk::binding(1, 0)]] Texture2D<float4> joints;
float4x4 jointAt(int i)
{
    int x = i % 256 * 4, y = i / 256;
    return transpose(float4x4(joints.Load(int3(x, y, 0)), joints.Load(int3(x + 1, y, 0)),
        joints.Load(int3(x + 2, y, 0)), joints.Load(int3(x + 3, y, 0))));
}
#else
[[vk::binding(1, 0)]] StructuredBuffer<float4x4> joints;
float4x4 jointAt(int i) { return joints[i]; }
#endif

// Shadow casters for another renderer's cube shadow maps (the vsd-render
// backend): each draw writes, for its view (light v / 6, cube face v % 6), the
// distance from the light over the light's far plane.
static const int kShadowLights = 8;
struct ShadowData
{
    float4x4 faceViewProj[kShadowLights * 6];
    float4 lightPos[kShadowLights];  // xyz: position, w: the far plane
};
[[vk::binding(2, 0)]] ConstantBuffer<ShadowData> shadow;

// A picture is a texture with its sampler. WebGPU has no such pair: there it
// is the texture alone, and all of them share one sampler.
#ifdef FX_WEB
[[vk::binding(1, 1)]] SamplerState pictureSampler;
typealias Picture = Texture2D<float4>;
extension Texture2D<float4>
{
    float4 Sample(float2 uv) { return this.Sample(pictureSampler, uv); }
    float4 SampleGrad(float2 uv, float2 gx, float2 gy) { return this.SampleGrad(pictureSampler, uv, gx, gy); }
}
#else
typealias Picture = Sampler2D;
#endif

[[vk::binding(0, 1)]] Picture baseTex;

// A decal's surface maps, on the same tiles as its picture.
[[vk::binding(0, 2)]] Picture reliefTex;   // rgb: normal, +Y to the picture's top; a: height, 1 at the surface
[[vk::binding(1, 2)]] Picture surfaceTex;  // r: occlusion, g: roughness, b: metal; a: what erosion takes last
[[vk::binding(2, 2)]] Picture glowTex;     // rgb: light added on top

// One push block for every pass (a package has one): 128 bytes, the push
// constant space every Vulkan device has. Meshes push MeshPush, particles
// ParticlePush (renderer3d.cpp); the accessors below read it as either.
struct Push
{
#ifdef FX_GL
    // MeshPush's integers as such: GLSL ES need not keep the bits of a float
    // that is not a number, or next to zero
    float4 v[6];
    int4 info;
    float4 last;
#else
    float4 v[8];
#endif
};
[[vk::push_constant]] ConstantBuffer<Push> pc;

// MeshPush: model (columns), color, emissive, info.
float4x4 meshModel() { return transpose(float4x4(pc.v[0], pc.v[1], pc.v[2], pc.v[3])); }
float4 meshColor() { return pc.v[4]; }      // material base colour times track tint
float4 meshEmissive() { return pc.v[5]; }   // rgb: material emissive + base * track emissive; w: unlit
// x: joint offset or -1, y: blend mode, z: joint count, w: shadow view
#ifdef FX_GL
int4 meshInfo() { return pc.info; }
#else
int4 meshInfo() { return asint(pc.v[6]); }
#endif

// ParticlePush.
float4 batchTint() { return pc.v[0]; }
float4 batchParams() { return pc.v[1]; }    // x: stretch, y: blend mode, z: orientation, w: shading
float4 batchUp() { return pc.v[2]; }        // xyz: the emitter's up axis, w: emissive
float4 batchAtlas() { return pc.v[3]; }     // x, y: tiles, z: erosion edge width, w: shadow view
float4 batchBase() { return pc.v[4]; }      // mesh particles: material base colour
// mesh particles: rows of the node's matrix
#ifdef FX_GL
float4 batchNode(int i) { return i == 0 ? pc.v[5] : i == 1 ? asfloat(pc.info) : pc.last; }
#else
float4 batchNode(int i) { return pc.v[5 + i]; }
#endif

// ---------------------------------------------------------------- shared

// Blend modes, as fx::BlendMode.
static const int BLEND_ALPHA = 0;
static const int BLEND_ADDITIVE = 1;
static const int BLEND_PREMULTIPLIED = 2;
static const int BLEND_MULTIPLY = 3;
static const int BLEND_SCREEN = 4;
static const int BLEND_SUBTRACT = 5;
static const int BLEND_CUTOUT = 6;  // no blending: fragment shaders discard below kCutoutAlpha
static const float kCutoutAlpha = 0.5;

// Particle looks, as fx::ParticleOrient and fx::ParticleShading.
static const int ORIENT_CAMERA = 0;
static const int ORIENT_VELOCITY = 1;
static const int ORIENT_HORIZONTAL = 2;
static const int ORIENT_VERTICAL = 3;
static const int SHADING_UNLIT = 0;
static const int SHADING_LIT = 1;
static const int SHADING_RIM = 2;

// What light `i` of the effect brings to a point, in display colour (0: out of
// its reach), and the direction it comes from. Near the lamp it stops rising;
// at its range it reaches zero without an edge.
float3 lightAt(int i, float3 world, out float3 l)
{
    float4 at = cam.lights[i * 3], color = cam.lights[i * 3 + 1], dir = cam.lights[i * 3 + 2];
    float3 to = at.xyz - world;
    float d = length(to);
    l = to / max(d, 1e-4);
    float x = min(d / at.w, 1.0);
    float window = 1.0 - x * x * x * x;
    float metre2 = dot(dir.xyz, dir.xyz);
    float cone = smoothstep(dir.w, color.w, -dot(l, dir.xyz) / sqrt(metre2));
    return color.rgb * (window * window * cone * metre2 / (metre2 + d * d));
}

// All of them on a matt surface. `wrap` lets the light reach round to the far
// side, 0 .. 1, as it does in smoke.
float3 lightsOn(float3 world, float3 n, float wrap)
{
    float3 sum = float3(0.0);
    int count = int(cam.lightCount.x);
    for (int i = 0; i < count; ++i) {
        float3 l;
        float3 c = lightAt(i, world, l);
        sum += c * max((dot(n, l) + wrap) / (1.0 + wrap), 0.0);
    }
    return sum;
}

// The lighting meshes and lit particles share: a key light, a sky fill, the
// effect's lights and, for meshes, a small highlight.
float3 shade(float3 base, float3 n, float3 v, float specular, float3 world, float wrap)
{
    float3 l = normalize(cam.lightDir.xyz);
    float diffuse = max(dot(n, l), 0.0);
    float sky = 0.5 + 0.5 * n.y;
    float3 h = normalize(l + v);
    float spec = pow(max(dot(n, h), 0.0), 32.0) * specular;
    return base * (0.25 + 0.2 * sky + 0.85 * diffuse + lightsOn(world, n, wrap)) + float3(spec);
}

// Whether the picture is of floats (render/glow_view.h): what passes 1 stays,
// for the glow, and nothing clips a colour on its way into a blend.
bool keepsBright() { return cam.sky.w > 0.5; }

// Over-bright colours keep their hue (scaled back by the largest channel)
// and only partly wash out to white, instead of clipping.
float3 belowOne(float3 rgb)
{
    float peak = max(rgb.r, max(rgb.g, rgb.b));
    if (peak > 1.0)
        rgb = lerp(rgb / peak, float3(1.0), 0.3 * clamp((peak - 1.0) / 2.0, 0.0, 1.0));
    return rgb;
}
// A surface's colour. In a picture of floats it passes 1 by a third at most:
// enough to glow, and little enough to keep its hue when the picture clips.
float3 rolloff(float3 rgb)
{
    float over = max(rgb.r, max(rgb.g, rgb.b)) - 1.0;
    return belowOne(rgb) * (keepsBright() ? 1.0 + saturate(over / 2.0) / 3.0 : 1.0);
}

// How much of a texel is left at an erosion of 0 (all) .. 1 (none): the
// faintest parts of `value` go first, over a soft edge.
float eroded(float value, float erosion, float edge)
{
    edge = max(edge, 1e-4);
    float from = erosion * (1.0 + edge) - edge;
    return smoothstep(from, from + edge, value);
}

// The colour a fragment writes for its blend mode's fixed-function setup.
float4 blendOutput(float4 c, int mode)
{
    if (keepsBright()) {
        // what an 8-bit target does by itself, where the blend needs it: an
        // alpha over 1 and those modes would turn the picture behind negative.
        // Subtract still can: the floor pass follows it.
        c.a = saturate(c.a);
        if (mode == BLEND_MULTIPLY || mode == BLEND_SCREEN || mode == BLEND_SUBTRACT) c.rgb = saturate(c.rgb);
    }
    if (mode == BLEND_PREMULTIPLIED || mode == BLEND_SCREEN)
        return float4(c.rgb * c.a, c.a);
    if (mode == BLEND_CUTOUT)
        return float4(c.rgb, 1.0);
    if (mode == BLEND_MULTIPLY)
        return float4(lerp(float3(1.0), c.rgb, c.a), 1.0);
    return c;
}

// A repeatable number per small cell of the model, so erosion eats it away
// in flecks.
float cellNoise(float3 p)
{
    float3 c = floor(p * 14.0);
    return frac(sin(dot(c, float3(12.9898, 78.233, 37.719))) * 43758.5453);
}

float3 rotate(float4 q, float3 v)
{
    return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v);
}

// The skinning matrix for a vertex, identity when the mesh has no skin.
float4x4 skinMatrix(uint4 jointIndices, float4 weights)
{
    float4x4 skin = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
    int4 info = meshInfo();
    if (info.x >= 0) {
        // Clamp the indices: a glTF file may name joints its skin doesn't have.
        int o = info.x;
        int4 j = min(int4(jointIndices), int4(info.z - 1)) + o;
        skin = weights.x * jointAt(j.x)
             + weights.y * jointAt(j.y)
             + weights.z * jointAt(j.z)
             + weights.w * jointAt(j.w);
    }
    return skin;
}

// Where a mesh particle's vertex lands: the node's rest transform, then the
// particle's size, rotation and position.
struct ParticleMeshPlace
{
    float3 local;
    float3 world;
    float3x3 nodeRot;
};
ParticleMeshPlace placeParticleMesh(float3 pos, float4 posSize, float4 rotation)
{
    ParticleMeshPlace p;
    p.nodeRot = float3x3(batchNode(0).xyz, batchNode(1).xyz, batchNode(2).xyz);
    float3 offset = float3(batchNode(0).w, batchNode(1).w, batchNode(2).w);
    p.local = mul(p.nodeRot, pos) + offset;
    p.world = posSize.xyz + rotate(rotation, p.local * posSize.w);
    return p;
}

// ---------------------------------------------------------------- lines

struct LineIn
{
    float3 pos : POSITION;
    float4 color : COLOR;
};
struct LineOut
{
    float4 pos : SV_Position;
    float4 color : COLOR;
};

[shader("vertex")]
[Pass("line")]
LineOut lineVS(LineIn i)
{
    LineOut o;
    o.color = i.color;
    o.pos = mul(cam.viewProj, float4(i.pos, 1.0));
    return o;
}

[shader("fragment")]
[Pass("line")]
[Topology(PrimitiveTopology.LineList)]
[Blend(BlendPreset.Alpha)]
[Depth(DepthTest.LessEqual, false)]
[Cull(CullMode.None)]
float4 lineFS(LineOut i) : SV_Target
{
    return i.color;
}

// ---------------------------------------------------------------- meshes

struct MeshIn
{
    float3 pos : POSITION;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    uint4 joints : BLENDINDICES;
    float4 weights : BLENDWEIGHT;
};
struct MeshOut
{
    float4 pos : SV_Position;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    float3 world : WORLD;
};

// apart from meshVS: an entry point that calls another hangs the compiler
MeshOut skinnedMesh(MeshIn i)
{
    float4x4 m = mul(meshModel(), skinMatrix(i.joints, i.weights));
    float4 world = mul(m, float4(i.pos, 1.0));
    MeshOut o;
    o.normal = mul((float3x3)m, i.normal);
    o.uv = i.uv;
    o.world = world.xyz;
    o.pos = mul(cam.viewProj, world);
    return o;
}

[shader("vertex")]
[Pass("mesh")]
MeshOut meshVS(MeshIn i) { return skinnedMesh(i); }

[shader("fragment")]
[Pass("mesh")]
[Blend(BlendPreset.Opaque)]
[Depth(DepthTest.LessEqual, true)]
[Cull(CullMode.None)]
float4 meshFS(MeshOut i) : SV_Target
{
    int4 info = meshInfo();
    float4 emissive = meshEmissive();
    float4 base = baseTex.Sample(i.uv) * meshColor();
    if (info.y == BLEND_CUTOUT && base.a < kCutoutAlpha) discard;
    float3 rgb;
    if (emissive.w > 0.5) {
        rgb = base.rgb;
    } else {
        float3 n = normalize(i.normal);
        float3 v = normalize(cam.camPos.xyz - i.world);
        if (dot(n, v) < 0.0) n = -n;  // double-sided
        rgb = shade(base.rgb, n, v, 0.25, i.world, 0.0);
    }
    rgb = rolloff(rgb + emissive.rgb);
    return blendOutput(float4(rgb, base.a), info.y);
}

// How far a decal, or light on a surface, is pulled towards the camera, as a share of the
// distance: enough to win the depth test against the surface it lies on,
// whichever pass wrote that.
static const float kDecalPull = 0.001;
// Light goes over depth that this renderer wrote from the same triangles: any
// more, and faces turned away shine through along a mesh's outline.
static const float kLightPull = 0.0002;

// ---------------------------------------------------------------- light
#ifndef FX_WEB  // the browser's body pass adds the lights itself

// The same mesh once more, over what another renderer drew: only what the
// effect's lights add, on the screen (its picture has its display colours).
// Pushes the tint as the colour, the material's linear base as the emissive and
// whether it is double-sided as info.w.
[shader("vertex")]
[Pass("light")]
MeshOut lightVS(MeshIn i)
{
    MeshOut o = skinnedMesh(i);
    o.pos = mul(cam.viewProj, float4(lerp(o.world, cam.camPos.xyz, kLightPull), 1.0));
    return o;
}

[shader("fragment")]
[Pass("light")]
[Blend(BlendPreset.Additive)]
[Depth(DepthTest.LessEqual, false)]
[Cull(CullMode.None)]
float4 lightFS(MeshOut i) : SV_Target
{
    float3 n = normalize(i.normal);
    if (dot(n, cam.camPos.xyz - i.world) < 0.0) {
        if (meshInfo().w == 0) discard;
        n = -n;
    }
    float3 base = toDisplay(baseTex.Sample(i.uv).rgb * meshEmissive().rgb) * meshColor().rgb;
    float3 c = base * lightsOn(i.world, n, 0.0);
    return float4(belowOne(c), 1.0);  // for a screen blend
}
#endif

// ---------------------------------------------------------------- decals

struct DecalIn
{
    // per vertex, of what receives the decal
    float3 pos : POSITION;
    float3 normal : NORMAL;
    uint4 joints : BLENDINDICES;
    float4 weights : BLENDWEIGHT;
    // per instance
    float4 row0 : DECAL0;    // rows of world -> the decal's unit box
    float4 row1 : DECAL1;
    float4 row2 : DECAL2;
    float4 color : DECAL3;
    float4 params : DECAL4;  // x: blend mode + DECAL_ flags, y: erosion, z: edge width, w: cos(max slope)
    float4 tile : DECAL5;    // xy: the tile's corner, zw: its size, in texture space
    float4 surface : DECAL6; // x: relief, y: depth in metres, z: roughness, w: glow
};
static const int DECAL_LIT = 8;
static const int DECAL_RELIEF = 16;   // each: there is such a map
static const int DECAL_SURFACE = 32;
static const int DECAL_GLOW = 64;
// WGSL allows no nointerpolation in a struct that plain functions take: hand
// them the fields they need.
struct DecalOut
{
    float4 pos : SV_Position;
    float3 normal : NORMAL;
    float3 world : WORLD;
    nointerpolation float4 row0 : ROW0;
    nointerpolation float4 row1 : ROW1;
    nointerpolation float4 row2 : ROW2;
    nointerpolation float4 color : COLOR;
    nointerpolation float4 params : PARAMS;
    nointerpolation float4 tile : TILE;
    nointerpolation float4 surface : SURFACE;
};

[shader("vertex")]
[Pass("decal")]
DecalOut decalVS(DecalIn i)
{
    float4x4 m = mul(meshModel(), skinMatrix(i.joints, i.weights));
    float4 world = mul(m, float4(i.pos, 1.0));
    DecalOut o;
    o.normal = mul((float3x3)m, i.normal);
    o.world = world.xyz;
    o.row0 = i.row0;
    o.row1 = i.row1;
    o.row2 = i.row2;
    o.color = i.color;
    o.params = i.params;
    o.tile = i.tile;
    o.surface = i.surface;
    o.pos = mul(cam.viewProj, float4(lerp(world.xyz, cam.camPos.xyz, kDecalPull), 1.0));
    return o;
}

float3 toLinear(float3 c) { return pow(max(c, float3(0.0)), float3(2.2)); }
float3 toDisplay(float3 c) { return pow(max(c, float3(0.0)), float3(1.0 / 2.2)); }

// What a wet or polished decal mirrors, in linear light: the room of
// fluid.slang's mirrored() with rows of lamps on its ceiling, which show how
// smooth a flat surface is. A rough surface sees it out of focus.
float3 mirrored(float3 r, float rough)
{
    float3 room = toLinear(cam.sky.rgb);
    float3 above = room * 1.5 + float3(0.34, 0.42, 0.52);
    float3 below = room * 0.5 + float3(0.015, 0.018, 0.022);
    float3 c = lerp(below, above, smoothstep(-0.25 - rough, 0.85 + rough, r.y));
    float lamp = smoothstep(0.80 - 0.5 * rough, 0.95, dot(r, normalize(cam.lightDir.xyz)));
    c += float3(1.5, 1.45, 1.35) * lamp * (1.0 - rough);
    float2 ceiling = r.xz / max(r.y, 0.05);
    float2 from = abs(frac(ceiling * float2(0.62, 0.34) + float2(0.8, 0.1)) - 0.5);
    float soft = 0.05 + 0.4 * rough;
    // 1 - smoothstep: its edges must rise, or SPIR-V leaves the result open
    float lamps = (1.0 - smoothstep(0.10 - soft, 0.10 + soft, from.x)) * (1.0 - smoothstep(0.36 - soft, 0.36 + soft, from.y));
    return c + float3(3.0, 3.3, 3.7) * lerp(lamps, 0.25, rough) * smoothstep(0.08, 0.4, r.y) * (1.0 - rough);
}

// A light's highlight on a surface, as GGX; a mirror's glint stays a few pixels
// wide. `nl` is how much of the light gets there.
float3 glint(float3 f0, float3 n, float3 v, float3 l, float nl, float rough)
{
    float3 h = normalize(l + v);
    float a = max(rough * rough, 0.012);
    float nh = max(dot(n, h), 0.0), nv = max(dot(n, v), 1e-3);
    float d = nh * nh * (a * a - 1.0) + 1.0;
    float k = 0.5 * a;
    float peak = a * a / (3.14159 * d * d) / (4.0 * lerp(nv, 1.0, k) * lerp(max(nl, 1e-3), 1.0, k));
    // (the dot of two unit vectors may round above 1, and pow() then gives NaN)
    float3 f = f0 + (1.0 - f0) * pow(saturate(1.0 - dot(v, h)), 5.0);
    return f * min(peak, 60.0) * nl;
}

// shade() for a surface with occlusion, roughness and metal. The diffuse part
// is shade()'s, so a flat rough decal matches one without maps; the highlight
// and the reflection add to it as light. `open` is how much of the key light
// gets there.
float3 shadeSurface(float3 base, float3 n, float3 v, float occlusion, float rough, float metal, float open, float3 world)
{
    float3 l = normalize(cam.lightDir.xyz);
    float nl = max(dot(n, l), 0.0) * open;
    float nv = max(dot(n, v), 1e-3);
    float sky = 0.5 + 0.5 * n.y;
    float3 diffuse = base * (1.0 - metal) * ((0.25 + 0.2 * sky + lightsOn(world, n, 0.0)) * occlusion + 0.85 * nl);

    float3 f0 = lerp(float3(0.04), toLinear(base), metal);
    float3 shine = glint(f0, n, v, l, nl, rough) * 2.0;
    int count = int(cam.lightCount.x);
    for (int i = 0; i < count; ++i) {
        float3 from;
        float3 c = lightAt(i, world, from);
        shine += glint(f0, n, v, from, max(dot(n, from), 0.0), rough) * c;
    }
    // the room; a rough surface scatters most of it
    float3 fr = f0 + (max(float3(1.0 - rough), f0) - f0) * pow(saturate(1.0 - nv), 5.0);
    shine += fr * mirrored(reflect(-v, n), rough) * occlusion * lerp(1.0, 0.35, rough);
    return toDisplay(toLinear(diffuse) + shine);
}

// Half a texel of a picture, over the tile: sampling closer to the tile's border
// would mix in the next tile. A decal's picture and maps differ in size.
float2 borderOf(Picture picture, float4 tile)
{
    float w, h;
    picture.GetDimensions(w, h);
    return 0.5 / (float2(w, h) * tile.zw);
}

float2 inTile(float2 uv, float4 tile, float2 border) { return tile.xy + clamp(uv, border, 1.0 - border) * tile.zw; }

// Depth under the surface, 0 .. 1, at `uv` of a decal's tile.
float reliefDepth(float4 tile, float2 uv, float2 border, float2 gx, float2 gy)
{
    return 1.0 - reliefTex.SampleGrad(inTile(uv, tile, border), gx, gy).a;
}

// How a step along `dir` moves over the tile while it goes one metre down (or
// up) through surface `n`.
float2 slide(float4 row0, float4 row2, float3 dir, float3 n)
{
    float3 along = (dir - n * dot(dir, n)) / max(abs(dot(dir, n)), 0.2);
    return float2(dot(row0.xyz, along), dot(row2.xyz, along));
}

[shader("fragment")]
[Pass("decal")]
[Blend(BlendPreset.Alpha)]
[Depth(DepthTest.LessEqual, false)]
[Cull(CullMode.None)]
float4 decalFS(DecalOut i) : SV_Target
{
    float4 world = float4(i.world, 1.0);
    float3 p = float3(dot(i.row0, world), dot(i.row1, world), dot(i.row2, world));
    float2 gx = ddx(p.xz) * i.tile.zw, gy = ddy(p.xz) * i.tile.zw;
    if (any(abs(p) > float3(0.5)))
        discard;
    int packed = int(i.params.x + 0.5);
    int mode = packed & 7;
    bool hasRelief = (packed & DECAL_RELIEF) != 0;

    float3 n = normalize(i.normal);
    float3 v = normalize(cam.camPos.xyz - i.world);
    if (dot(n, v) < 0.0) n = -n;  // double-sided
    // Surfaces turned too far from the projector would only get a smear.
    float facing = dot(n, normalize(i.row1.xyz));
    float fade = smoothstep(i.params.w - 0.1, i.params.w, facing);
    // ... and the box's top and bottom end softly.
    fade *= 1.0 - smoothstep(0.4, 0.5, abs(p.y));

    float2 uv = p.xz + 0.5;  // the texture's top is -Z
    float2 reliefBorder = borderOf(reliefTex, i.tile);

    // Depth: follow the view ray down into the relief to where it lands, then
    // look from there to the light.
    float open = 1.0;
    if (hasRelief && i.surface.y > 0.0) {
        float2 whole = slide(i.row0, i.row2, -v, n) * i.surface.y;  // over the tile, from top to bottom
        int steps = int(lerp(40.0, 14.0, saturate(dot(n, v))));
        float stride = 1.0 / float(steps);
        float at = 0.0;
        for (int s = 0; s < steps && reliefDepth(i.tile, uv + whole * at, reliefBorder, gx, gy) > at; ++s)
            at += stride;
        // it went under within the last step: halve that down
        float above = max(at - stride, 0.0);
        for (int s = 0; s < 5; ++s) {
            float mid = 0.5 * (above + at);
            if (reliefDepth(i.tile, uv + whole * mid, reliefBorder, gx, gy) > mid) above = mid;
            else at = mid;
        }
        uv += whole * at;
        // The view left the tile under the surface: the decal ends here, or its
        // border would be drawn out.
        if (any(abs(uv - 0.5) > float2(0.5)))
            discard;
        if ((packed & DECAL_LIT) != 0) {
            float3 l = normalize(cam.lightDir.xyz);
            float2 up = slide(i.row0, i.row2, l, n) * i.surface.y;
            float block = 0.0;
            for (int s = 1; s <= 10; ++s) {
                float rise = at * float(s) / 10.0;
                float gap = (at - rise) - reliefDepth(i.tile, uv + up * rise, reliefBorder, gx, gy);
                block = max(block, gap / (0.15 + rise));
            }
            open = 1.0 - saturate(block * 2.5);
        }
    }

    float4 t = baseTex.SampleGrad(inTile(uv, i.tile, borderOf(baseTex, i.tile)), gx, gy);
    float4 surface = (packed & DECAL_SURFACE) != 0
        ? surfaceTex.SampleGrad(inTile(uv, i.tile, borderOf(surfaceTex, i.tile)), gx, gy) : float4(1.0, 1.0, 0.0, 1.0);
    float left = eroded(t.a * surface.a, i.params.y, i.params.z);
    t.a *= left;
    float4 c = t * i.color;
    float rough = surface.g * i.surface.z;
    if ((packed & DECAL_LIT) != 0) {
        if ((packed & (DECAL_RELIEF | DECAL_SURFACE)) != 0 || rough < 1.0) {
            float3 bent = n;
            if (hasRelief) {
                float3 m = reliefTex.SampleGrad(inTile(uv, i.tile, reliefBorder), gx, gy).rgb * (255.0 / 127.0) - 128.0 / 127.0;
                float3 right = i.row0.xyz - n * dot(i.row0.xyz, n);
                float3 top = n * dot(i.row2.xyz, n) - i.row2.xyz;
                bent = right / max(length(right), 1e-6) * m.x * i.surface.x
                    + top / max(length(top), 1e-6) * m.y * i.surface.x + n * max(m.z, 0.05);
                bent = normalize(bent);
            }
            c.rgb = shadeSurface(c.rgb, bent, v, surface.r, rough, surface.b, open, i.world);
        } else {
            c.rgb = shade(c.rgb, n, v, 0.0, i.world, 0.0);
        }
    }
    float3 glow = (packed & DECAL_GLOW) != 0
        ? glowTex.SampleGrad(inTile(uv, i.tile, borderOf(glowTex, i.tile)), gx, gy).rgb * i.surface.w : float3(0.0);
    c.a *= fade;
    // Over paint the glow adds light of its own, where the picture is clear
    // too. The other modes have one colour, and it joins that.
    if ((packed & DECAL_GLOW) != 0 && mode == BLEND_PREMULTIPLIED) {
        glow *= i.color.a * fade * left;
        if (max(c.a, max(glow.r, max(glow.g, glow.b))) <= 0.002) discard;
        return float4(rolloff(rolloff(c.rgb) * c.a + glow), c.a);
    }
    c.rgb = rolloff(c.rgb + glow);
    if (mode == BLEND_CUTOUT ? c.a < kCutoutAlpha : c.a <= 0.002) discard;
    return blendOutput(c, mode);
}

// ---------------------------------------------------------------- sprites

struct ParticleIn
{
    float4 posSize : PARTICLE0;  // xyz, size
    float4 color : PARTICLE1;
    float4 velRot : PARTICLE2;   // velocity, rotation in degrees
    float4 extra : PARTICLE3;    // x: atlas tile, y: erosion, z: a random number
};
struct ParticleOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;       // within the tile, v down
    float4 color : COLOR;
    float4 tile : TILE;          // xy: the tile's corner, zw: its size, in texture space
    float erosion : EROSION;
    float3 right : RIGHT;        // the quad's axes and where it is, for lit sprites
    float3 up : UP;
    float3 world : WORLD;
};

[shader("vertex")]
[Pass("particle")]
ParticleOut particleVS(ParticleIn i, uint vertex : SV_VulkanVertexID)
{
    // two triangles from the vertex index
    const float2 corners[6] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1) };
    float2 c = corners[vertex];
    float4 atlas = batchAtlas(), up4 = batchUp(), params = batchParams();
    ParticleOut o;
    o.uv = float2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);  // the texture's top is the quad's up
    o.color = i.color * batchTint();
    o.erosion = i.extra.y;
    float2 tiles = max(atlas.xy, float2(1.0));
    float tile = floor(i.extra.x + 0.5);
    o.tile = float4(float2(tile - tiles.x * floor(tile / tiles.x), floor(tile / tiles.x)) / tiles, 1.0 / tiles);

    float3 pos = i.posSize.xyz;
    float size = i.posSize.w * 0.5;
    float3 vel = i.velRot.xyz;
    int orient = int(params.z + 0.5);
    float3 viewDir = normalize(pos - cam.camPos.xyz);

    // The quad's two axes, with their lengths.
    float3 right = cam.camRight.xyz * size;
    float3 up = cam.camUp.xyz * size;
    float spin = 0.0;  // degrees the quad turns in its own plane
    if (orient == ORIENT_VELOCITY) {
        // the quad's long side follows the motion on screen
        float3 along = vel - dot(vel, viewDir) * viewDir;
        float speed = length(along);
        if (speed > 1e-4) {
            float3 axis = along / speed;
            right = normalize(cross(axis, viewDir)) * size;
            up = axis * size * (1.0 + params.x * length(vel));
        } else {
            spin = i.velRot.w;
        }
    } else if (orient == ORIENT_HORIZONTAL) {
        // Flat on the emitter's ground plane: right on +Z and top on +X under
        // the world's up, carried to the emitter's up by the shortest turn,
        // so the heading does not jump as the emitter tilts. Mesh particles
        // lie the same way (fx::meshParticleRotation).
        float3 n = up4.xyz;
        float4 q = n.y < -0.9999 ? float4(1.0, 0.0, 0.0, 0.0) : normalize(float4(n.z, 0.0, -n.x, 1.0 + n.y));
        right = rotate(q, float3(0.0, 0.0, 1.0)) * size;
        up = rotate(q, float3(1.0, 0.0, 0.0)) * size;
        spin = i.velRot.w;
    } else if (orient == ORIENT_VERTICAL) {
        // upright, turning about the up axis to face the camera
        float3 axis = up4.xyz;
        float3 side = cross(axis, viewDir);
        float len = length(side);
        right = (len > 1e-4 ? side / len : cam.camRight.xyz) * size;
        up = axis * size;
    } else {
        spin = i.velRot.w;
    }
    // Turn the axes themselves, so lit sprites get normals that turn with
    // the quad and the light stays put.
    if (spin != 0.0) {
        float a = radians(spin);
        float s = sin(a), co = cos(a);
        float3 r0 = right;
        right = r0 * co + up * s;
        up = up * co - r0 * s;
    }
    pos += right * c.x + up * c.y;
    o.right = right;
    o.up = up;
    o.world = pos;
    o.pos = mul(cam.viewProj, float4(pos, 1.0));
    return o;
}

// The colour of a sprite or ribbon.
float4 spriteColor(ParticleOut i)
{
    float4 atlas = batchAtlas(), params = batchParams();
    int mode = int(params.y + 0.5);
    int shading = int(params.w + 0.5);
    // Half a texel in from the tile's edge, so tiles do not bleed.
    float w, h;
    baseTex.GetDimensions(w, h);
    float2 inset = 0.5 / (float2(w, h) * i.tile.zw);
    float2 uv = atlas.x * atlas.y > 1.5 ? clamp(i.uv, inset, 1.0 - inset) : i.uv;
    float4 t = baseTex.Sample(i.tile.xy + uv * i.tile.zw);
    float textureAlpha = t.a;
    float erosion = eroded(t.a, i.erosion, atlas.z);
    t.a *= erosion;
    float4 c = t * i.color;

    if (shading != SHADING_UNLIT) {
        // Light the sprite as the half of a ball that faces the camera.
        float2 p = float2(i.uv.x, 1.0 - i.uv.y) * 2.0 - 1.0;
        float z = sqrt(max(1.0 - dot(p, p), 0.0));
        float3 v = normalize(cam.camPos.xyz - i.world);
        float3 right = normalize(i.right), up = normalize(i.up);
        float3 face = normalize(cross(right, up));
        if (dot(face, v) < 0.0) face = -face;
        float3 n = normalize(right * p.x + up * p.y + face * z);
        if (shading == SHADING_LIT) {
            c.rgb = shade(c.rgb, n, v, 0.0, i.world, 0.5) + c.rgb * batchUp().w;
        } else {
            // A glassy ball: bright at the silhouette, nearly clear in the
            // middle. The outline is the ball's, so a soft texture still
            // gives a crisp rim; the texture tints it and fills the middle.
            float rim = pow(1.0 - max(dot(n, v), 0.0), 1.2);
            float ball = 1.0 - smoothstep(0.94, 1.0, length(p));
            c.rgb *= 1.0 + batchUp().w;
            c.a = i.color.a * erosion * ball * lerp(0.12 * textureAlpha, 1.0, rim);
        }
    }
    if (mode == BLEND_CUTOUT ? c.a < kCutoutAlpha : c.a <= 0.002) discard;
    return blendOutput(c, mode);
}

[shader("fragment")]
[Pass("particle")]
[Blend(BlendPreset.Alpha)]
[Depth(DepthTest.LessEqual, false)]
[Cull(CullMode.None)]
float4 particleFS(ParticleOut i) : SV_Target { return spriteColor(i); }

// ---------------------------------------------------------------- ribbons

// A trail's points lie in the instance buffer as particles, head first, and an
// instance is the strip from one to the next. The buffer is bound twice, the
// second time one point on.
struct RibbonIn
{
    float4 posSize : PARTICLE0;  // xyz, full width
    float4 color : PARTICLE1;
    float4 velRot : PARTICLE2;   // along the trail, or a blade's side; w: u of the texture
    float4 extra : PARTICLE3;    // x: 1 on a trail's last point, y: erosion
    float4 posSize2 : NEXT0;
    float4 color2 : NEXT1;
    float4 velRot2 : NEXT2;
    float4 extra2 : NEXT3;
};

// Across a trail as seen from the camera.
float3 ribbonSide(float3 at, float3 dir)
{
    float3 side = cross(dir, normalize(at - cam.camPos.xyz));
    float len = length(side);
    return len > 1e-4 ? side / len : cam.camRight.xyz;
}

[shader("vertex")]
[Pass("ribbon")]
ParticleOut ribbonVS(RibbonIn i, uint vertex : SV_VulkanVertexID)
{
    // x: which end, y: which side
    const float2 corners[6] = { float2(0, -1), float2(1, -1), float2(1, 1), float2(0, -1), float2(1, 1), float2(0, 1) };
    float2 c = corners[vertex];
    bool next = c.x > 0.5;
    float4 at = next ? i.posSize2 : i.posSize;
    float4 dir = next ? i.velRot2 : i.velRot;
    float3 side = dir.xyz;
    if (batchParams().z < 0.5) {
        side = ribbonSide(at.xyz, dir.xyz);
        // Where the trail turns back as seen, its sides change places: keep
        // the strip from crossing itself.
        if (next && dot(side, ribbonSide(i.posSize.xyz, i.velRot.xyz)) < 0.0) side = -side;
    }
    // From a trail's last point there is no strip: make it empty.
    float width = i.extra.x > 0.5 ? 0.0 : at.w * 0.5;
    if (i.extra.x > 0.5) at = i.posSize;
    ParticleOut o;
    o.right = side * width;
    o.up = side * width;
    o.world = at.xyz + side * width * c.y;
    o.uv = float2(dir.w, 0.5 - c.y * 0.5);
    o.color = (next ? i.color2 : i.color) * batchTint();
    o.erosion = next ? i.extra2.y : i.extra.y;
    o.tile = float4(0.0, 0.0, 1.0, 1.0);
    o.pos = mul(cam.viewProj, float4(o.world, 1.0));
    return o;
}

[shader("fragment")]
[Pass("ribbon")]
[Blend(BlendPreset.Alpha)]
[Depth(DepthTest.LessEqual, false)]
[Cull(CullMode.None)]
float4 ribbonFS(ParticleOut i) : SV_Target { return spriteColor(i); }

// ---------------------------------------------------------------- mesh particles

struct ParticleMeshIn
{
    // per vertex
    float3 pos : POSITION;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    // per instance
    float4 posSize : PARTICLE0;   // xyz, size (a scale on the model)
    float4 color : PARTICLE1;
    float4 rotation : PARTICLE2;  // quaternion xyzw
    float4 extra : PARTICLE3;     // y: erosion, z: a random number
};
struct ParticleMeshOut
{
    float4 pos : SV_Position;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    float3 world : WORLD;
    float4 color : COLOR;
    float4 local : LOCAL;         // xyz: position in the model, w: erosion
};

[shader("vertex")]
[Pass("particleMesh")]
ParticleMeshOut particleMeshVS(ParticleMeshIn i)
{
    ParticleMeshPlace p = placeParticleMesh(i.pos, i.posSize, i.rotation);
    ParticleMeshOut o;
    o.normal = rotate(i.rotation, mul(p.nodeRot, i.normal));
    o.uv = i.uv;
    o.world = p.world;
    o.color = i.color * batchTint() * batchBase();
    o.local = float4(p.local + i.extra.z * 7.0, i.extra.y);
    o.pos = mul(cam.viewProj, float4(p.world, 1.0));
    return o;
}

[shader("fragment")]
[Pass("particleMesh")]
[Blend(BlendPreset.Alpha)]
[Depth(DepthTest.LessEqual, false)]
[Cull(CullMode.None)]
float4 particleMeshFS(ParticleMeshOut i) : SV_Target
{
    float4 params = batchParams();
    int mode = int(params.y + 0.5);
    int shading = int(params.w + 0.5);
    float4 c = baseTex.Sample(i.uv) * i.color;
    if (i.local.w > 0.0) {
        if (eroded(cellNoise(i.local.xyz), i.local.w, batchAtlas().z) < 0.5) discard;
    }
    if (shading != SHADING_UNLIT) {
        float3 n = normalize(i.normal);
        float3 v = normalize(cam.camPos.xyz - i.world);
        if (dot(n, v) < 0.0) n = -n;  // double-sided
        if (shading == SHADING_LIT) {
            c.rgb = shade(c.rgb, n, v, 0.25, i.world, 0.0) + c.rgb * batchUp().w;
        } else {
            float rim = pow(1.0 - max(dot(n, v), 0.0), 1.5);
            c.rgb *= 1.0 + batchUp().w;
            c.a *= 0.12 + 0.88 * rim;
        }
    }
    c.rgb = rolloff(c.rgb);
    if (mode == BLEND_CUTOUT ? c.a < kCutoutAlpha : c.a <= 0.002) discard;
    return blendOutput(c, mode);
}

// ---------------------------------------------------------------- shadow casters
#ifndef FX_WEB  // the browser has no shadows

// The light-space distance vsd-render's own casters write: from the view's
// light, over its far plane, into R (the pipeline masks the rest). The texels
// the colour pass would discard, or barely show, cast nothing: below half
// opacity after the base texture, and what erosion has eaten.
// The colour passes' inputs without the normal, which a caster never reads
// (Slang drops an unread input from the SPIR-V, and the pipeline would then
// feed an attribute nothing consumes).
struct MeshShadowIn
{
    float3 pos : POSITION;
    float2 uv : TEXCOORD0;
    uint4 joints : BLENDINDICES;
    float4 weights : BLENDWEIGHT;
};
struct ParticleMeshShadowIn
{
    float3 pos : POSITION;
    float2 uv : TEXCOORD0;
    float4 posSize : PARTICLE0;
    float4 color : PARTICLE1;
    float4 rotation : PARTICLE2;
    float4 extra : PARTICLE3;
};

struct ShadowOut
{
    float4 pos : SV_Position;
    float3 world : WORLD;
    nointerpolation int view : VIEW;
    float alpha : ALPHA;
    float2 uv : TEXCOORD0;
    float4 local : LOCAL;             // mesh particles: xyz the erosion cell, w the erosion (0: none)
    nointerpolation float edge : EDGE;  // the erosion edge width
};

ShadowOut meshShadow(MeshShadowIn i, int view)
{
    float4 world = mul(meshModel(), mul(skinMatrix(i.joints, i.weights), float4(i.pos, 1.0)));
    ShadowOut o;
    o.world = world.xyz;
    o.view = view;
    o.alpha = meshColor().a;
    o.uv = i.uv;
    o.local = float4(0.0);
    o.edge = 0.0;
    o.pos = mul(shadow.faceViewProj[view], world);
    return o;
}

ShadowOut particleMeshShadow(ParticleMeshShadowIn i, int view)
{
    ParticleMeshPlace p = placeParticleMesh(i.pos, i.posSize, i.rotation);
    ShadowOut o;
    o.world = p.world;
    o.view = view;
    o.alpha = i.color.a * batchTint().a * batchBase().a;
    o.uv = i.uv;
    o.local = float4(p.local + i.extra.z * 7.0, i.extra.y);  // as particleMeshVS
    o.edge = batchAtlas().z;
    o.pos = mul(shadow.faceViewProj[view], float4(p.world, 1.0));
    return o;
}

[shader("vertex")]
[Pass("meshShadow")]
ShadowOut meshShadowVS(MeshShadowIn i)
{
    return meshShadow(i, meshInfo().w);
}

[shader("vertex")]
[Pass("particleMeshShadow")]
ShadowOut particleMeshShadowVS(ParticleMeshShadowIn i)
{
    return particleMeshShadow(i, int(batchAtlas().w));
}

#ifndef FX_NO_MULTIVIEW
[shader("vertex")]
[Pass("meshShadowMV")]
ShadowOut meshShadowMVVS(MeshShadowIn i, uint view : SV_ViewID)
{
    return meshShadow(i, int(view));
}

[shader("vertex")]
[Pass("particleMeshShadowMV")]
ShadowOut particleMeshShadowMVVS(ParticleMeshShadowIn i, uint view : SV_ViewID)
{
    return particleMeshShadow(i, int(view));
}
#endif

[shader("fragment")]
[Pass("meshShadow")]
[Pass("particleMeshShadow")]
#ifndef FX_NO_MULTIVIEW
[Pass("meshShadowMV")]
[Pass("particleMeshShadowMV")]
#endif
[Blend(BlendPreset.Opaque)]
[ColorWrite(ColorR)]
[Depth(DepthTest.Less, true)]
[Cull(CullMode.None)]
float4 shadowFS(ShadowOut i) : SV_Target
{
    if (baseTex.Sample(i.uv).a * i.alpha < kCutoutAlpha)
        discard;
    if (i.local.w > 0.0 && eroded(cellNoise(i.local.xyz), i.local.w, i.edge) < 0.5)
        discard;
    float4 light = shadow.lightPos[i.view / 6];
    return float4(clamp(length(i.world - light.xyz) / light.w, 0.0, 1.0), 0.0, 0.0, 0.0);
}
#endif

// ---------------------------------------------------------------- floor
//
// An 8-bit target stops at black under a subtract draw; one of floats goes on
// below it, and what is drawn next would have to fill that up first. This
// raises the picture to 0 again, by a max blend that the renderers set.

[shader("vertex")]
[Pass("floor")]
float4 floorVS(uint vertex : SV_VulkanVertexID) : SV_Position
{
    // one triangle over the viewport, in front of everything
    return float4(vertex == 1 ? 3.0 : -1.0, vertex == 2 ? 3.0 : -1.0, 0.0, 1.0);
}

[shader("fragment")]
[Pass("floor")]
[Depth(DepthTest.Always, false)]
[Cull(CullMode.None)]
float4 floorFS() : SV_Target
{
    return float4(0.0);
}
