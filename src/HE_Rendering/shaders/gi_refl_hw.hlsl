// GI reflections - HARDWARE ray tracing variant (DXR 1.1 inline RayQuery, SM 6.5, compiled offline by dxc - FXC cannot
// target SM 6): kGiReflCSHLSL (HlslSources.h) with its two software traversals - the closest hit over the instance list
// and the any-hit of the sun / local-light shadow rays at the hit - replaced by ray queries over the TLAS the diffuse GI
// builds each frame. Everything else (cbuffer, t0/t1/t5/t6/t7..t12, u0, the hit shading, the landscape colour, the DDGI
// sampling, the cone jitter, the sky cube at t12) is the SW kernel's text; only the TLAS at t13 is new, a root SRV.
//
// The hit triangle: the host builds each HW BLAS from the SW BVH's triangle array in ITS order (non-indexed), so the
// query's primitive index is the triangle's number inside that mesh's slice of giTris[]; adding the instance's triOffset
// gives the very index the SW traversal returns, and giHitNormal() reads the same triangle. InstanceID is the position in
// giInsts[] (the reflection-only copy of the instance list, same order as the TLAS).
//
// SYNC: hand-kept copy of kGiReflCSHLSL, GENERATED once from it by scripts/gen_gi_refl_hw_hlsl.py; change the SW kernel
// and regenerate (the Vulkan twin is shaders/gi_refl_hw.comp).

struct GiNode { float4 d0; float4 d1; }; // d0.xyz bmin, d0.w leftFirst (int bits), d1.xyz bmax, d1.w triCount (int bits)
struct GiTri  { float4 v0; float4 v1; float4 v2; };
struct GiInst { float4x4 invTransform; float4 baseColor; int4 offsets; }; // offsets.x = nodeOffset, .y = triOffset
StructuredBuffer<GiNode> giNodes : register(t2);
StructuredBuffer<GiTri>  giTris  : register(t3);
StructuredBuffer<GiInst> giInsts : register(t4);
cbuffer GiCountCB : register(b1) { int4 uGiCount; }; // x = instance count


cbuffer GiReflCB : register(b0)
{
    float4 uCamPos;      // xyz = camera world position
    float4 uSunDir;      // xyz = direction TOWARD the sun, w = local light count
    float4 uSunColor;    // rgb = sun radiance * intensity
    float4 uAmbient;     // rgb = never-black floor applied at a hit
    float4 uGridOrigin;  // xyz = probe-grid origin, w = spacing
    float4 uGridCounts;  // xyz = probes per axis, w = probes per atlas row
    float4 uReflParams;  // x = max ray distance, y = max roughness, z = indirect intensity, w = probe atlases valid
    float4 uFrame;       // x = jitter seed, y = width, z = height, w = 1 -> glossy cone jitter
    float4 uRays;        // x = rays per glossy pixel (tier), z = 1 -> uSkyRefl holds this frame's sky,
                         // w = radians per screen pixel (the real output height/FOV), the RVT hit's footprint
    float4 uLightPosRange[8];  // xyz pos, w range
    float4 uLightColorType[8]; // rgb colour*intensity, w type (1 point, 2 spot)
    float4 uLightDirCos[8];    // xyz spot travel dir, w cos(half angle)
    // The TILE landscape's ground (LandscapeWorldComponent): no mesh, so in no instance list. Its height clipmap at t22,
    // as in the shadow kernels (kGiHeightfieldHLSL has the same block).
    float4x4 uHfWorldToLocal;  // a pure translation
    float4   uHfParams;        // x = 1/sizeX, y = 1/sizeZ, z = res-1 (texels per axis), w = enabled
    float4   uHfParams2;       // x = top mip level, y = max height, w = march at most this many steps
    float4   uGround;          // x = its entry in giLands + 1 (0 = not an auto landscape), y = its material in giMats
};
Texture2D<float4>   uGPos   : register(t0); // prepass world position, a >= 1 valid geometry
Texture2D<float4>   uGNorm  : register(t1); // prepass world normal, a = receiver roughness
Texture2D<float4>   uGIIrr  : register(t5); // DDGI irradiance atlas
Texture2D<float2>   uGIVis  : register(t6); // DDGI visibility atlas
RWTexture2D<float4> uOut    : register(u0); // rgb radiance, a confidence
SamplerState        uLinSamp : register(s1); // linear + clamp

// Painted / auto landscape — HE::GiLandscape; host mirror GILandGpu (224 bytes). cfg: xy = 1/(sizeX,sizeZ),
// z = uvTiling, w = layer count (< 0 = auto landscape: layer = Grass/Dirt/Rock/Snow means, autoWet/autoSlope/
// autoSnow as in GiLandscape.h). rvtA/rvtB: drawn from the Runtime Virtual Texture — the consumer's RvtVolumeA/B
// (RvtLookup.h; rvtB.w = mip count, 0 = not from pages), see giRvtAlbedo below.
struct GiLand { float4x4 worldToLocal; float4 cfg; float4 layer[4]; float4 autoWet; float4 autoSlope; float4 autoSnow; float4 rvtA; float4 rvtB; };
StructuredBuffer<GiLand> giLands : register(t7);
Texture2D<float4> uLandW0 : register(t8);   // one weightmap per landscape, in giLands order
Texture2D<float4> uLandW1 : register(t9);
Texture2D<float4> uLandW2 : register(t10);
Texture2D<float4> uLandW3 : register(t11);
// The real sky (clouds, weather) around the camera for rays that miss, baked each frame (D3D12Renderer::renderSkyReflCube).
// uRays.z = 0: no bake, a miss returns nothing and the composite's cloudless cubemap shows instead.
TextureCube<float4> uSkyRefl : register(t12);
// A landscape drawn from the RVT (giLands[].rvtB.w > 0): its page table (one per landscape, in giLands order) and the
// pool's albedo (hot sRGB view, cold BC7 with bit 23 of the table entry) a hit reads instead of the folded means.
// Bound through the same host convention as D3D12's material draws (RvtLookup.h t40..t46) — valid null views when no
// landscape reads the RVT this frame (D3D12Renderer::runGiReflections / D3D11 leaves them unbound and unread).
Texture2D<uint>         uRvtTable0 : register(t14);
Texture2D<uint>         uRvtTable1 : register(t15);
Texture2D<uint>         uRvtTable2 : register(t16);
Texture2D<uint>         uRvtTable3 : register(t17);
Texture2DArray<float4>  uRvtHot    : register(t18);
Texture2DArray<float4>  uRvtCold   : register(t19);
// What a hit shows: the materials of the ray tracing scene and their textures (HE::GiMaterialGpu and
// HE::GiSurfaceTable, GiSurfaceTable.h). A colour = tile(uv * xf.xy + xf.zw)[channel] * mul + add.
struct GiMat { float4 base; float4 baseUv; float4 baseAdd; float4 emis; float4 emisUv; float4 emisAdd; float4 mask; float4 maskUv; float4 misc; };
StructuredBuffer<GiMat> giMats   : register(t20);
Texture2DArray<float4>  uGiTiles : register(t21); // 256 x 256 sRGB with 9 mips, one layer per texture
SamplerState            uWrapSamp : register(s2); // trilinear + wrap
Texture2D<float>        uHf      : register(t22); // the tile landscape's heights, a max pyramid in the mips
// The ray being traced, for the hole test (giHoleAt), and what a pixel covers along it: x per metre, y at its start.
static float3 gRayO, gRayD;
static float2 gPixel;
bool giHoleAt(int inst, int tri, float t);

static const int kOctSize = 8; // must match the host's kGIProbeOctSize

// Auto landscape material at a hit: the graph's masks from the hit's slope and world height over the slices' mean
// colours. Mirrors HE::giAutoLandscapeAlbedo (GiLandscape.h) and the GL/Metal/Vulkan kernels line for line.
float3 giAutoLandAlbedo(GiLand L, float3 pos, float3 n)
{
    float slope = saturate(1.0 - n.y);
    float rs = L.autoSlope.x, rb = L.autoSlope.y;
    float dirt  = saturate(L.autoSlope.z + smoothstep(rs - rb, rs, slope));
    float3 ground = lerp(L.layer[0].rgb, L.layer[1].rgb, dirt);
    float rock  = smoothstep(rs, rs + rb, slope);
    float3 s1   = lerp(ground, L.layer[2].rgb, rock);
    float snow  = smoothstep(L.autoSnow.x, L.autoSnow.x + L.autoSnow.y, pos.y)
                * (1.0 - smoothstep(L.autoSnow.z, L.autoSnow.z + 0.1, slope));
    float3 s2   = lerp(s1, L.layer[3].rgb, snow);
    float pms   = L.autoSlope.w;
    float flat_ = (1.0 - smoothstep(0.2 * pms, pms, slope)) * (1.0 - snow);
    return lerp(s2, L.autoWet.rgb, L.autoWet.w * flat_);
}

// How far one pixel's footprint stretches in world XZ where the ray meets the surface — the rasterizer's largest XZ
// derivative: 1/cos of the incidence along the in-surface ray direction, times that direction's XZ share (a cliff
// hit from above stretches upwards, not across the ground), never below the unstretched side. Mirrors the Metal
// kernel's giRvtStretch (MetalRenderer.mm) line for line.
float giRvtStretch(float3 rd, float3 n)
{
    float c  = max(abs(dot(rd, n)), 0.1);
    float3 t = rd - n * dot(rd, n);
    float lt = length(t);
    return max((lt > 1e-4 ? length(t.xz) / lt : 1.0) / c, 1.0);
}

// A landscape drawn from the Runtime Virtual Texture: the hit's colour from the pages (the real ground, textures and
// all) instead of the folded means above. RvtLookup.h's page math: the nearest page at the mip whose texel matches
// `footprint` (metres the reflected pixel covers there), the table already pointing a missing page at its nearest
// coarser one. Returns false (no page there, or this landscape is not drawn from a Runtime Virtual Texture) so the
// caller falls back to the paint/auto means. Mirrors MetalRenderer.mm's giRvtAlbedo (HW and SW kernels) line for
// line — rvtB.y = border + 256 * volume id (fmod), bit 23 of the table entry = the cold (BC7) pool. `li` (not a
// Texture2D parameter: fxc does not take resource objects through a ternary/local) selects this landscape's page
// table among uRvtTable0..3; the pool (uRvtHot/uRvtCold) is the same for every landscape.
bool giRvtAlbedo(GiLand L, int li, float3 hitPos, float footprint, out float3 albedoOut)
{
    albedoOut = float3(0.0, 0.0, 0.0);
    if (L.rvtB.w < 0.5) return false;
    float2 uv = (hitPos.xz - L.rvtA.xy) / max(L.rvtA.z, 1e-3);
    if (uv.x < 0.0 || uv.y < 0.0 || uv.x >= 1.0 || uv.y >= 1.0) return false;
    int mipCount = max(int(L.rvtB.w + 0.5), 1);
    int pps0     = max(int(L.rvtB.z + 0.5), 1);
    int mip = clamp(int(floor(log2(max(footprint / max(L.rvtA.w, 1e-4), 1.0)))), 0, mipCount - 1);
    int pps = max(pps0 >> mip, 1);
    int2 pg = clamp(int2(uv * float(pps)), int2(0, 0), int2(pps - 1, pps - 1));
    uint e = (li == 0) ? uRvtTable0.Load(int3(pg, mip))
           : (li == 1) ? uRvtTable1.Load(int3(pg, mip))
           : (li == 2) ? uRvtTable2.Load(int3(pg, mip))
                       : uRvtTable3.Load(int3(pg, mip));
    if (e == 0xFFFFFFFFu) return false;
    int slot = int(e & 0x7FFFFFu);
    int eff  = int((e >> 24) & 0x3Fu);
    int ppsE = max(pps0 >> eff, 1);
    float2 g  = uv * float(ppsE);
    float ps = L.rvtB.x, bd = fmod(L.rvtB.y, 256.0);
    float2 tuv = (bd + frac(g) * ps) / (ps + 2.0 * bd);
    albedoOut = ((e & 0x800000u) != 0u) ? uRvtCold.SampleLevel(uLinSamp, float3(tuv, float(slot)), 0.0).rgb
                                        : uRvtHot.SampleLevel(uLinSamp, float3(tuv, float(slot)), 0.0).rgb;
    return true;
}

// Closest hit with the triangle index (the shadow/probe kernels use the cheaper
// pair above and fake the normal with -rayDir; a mirror needs the real one).
RaytracingAccelerationStructure uTlas : register(t13);   // this frame's TLAS (instance ID = giInsts index), a root SRV

// Closest hit over the TLAS. Returns the instance (its giInsts index) or -1; `triOut` is the hit triangle's index into
// giTris[] (the instance's slice offset + the query's primitive index), `tOut` the distance along `d` (normalised by
// every caller, so it is a world distance). FORCE_OPAQUE matches the SW kernel (no any-hit shading); the instance descs
// set TRIANGLE_CULL_DISABLE (the SW Moeller-Trumbore is two-sided).
int giSceneClosestHitTri(float3 o, float3 d, float tMin, float tMax, out float tOut, out int triOut)
{
    RayDesc ray;
    ray.Origin    = o;
    ray.Direction = d;
    ray.TMin      = tMin;
    ray.TMax      = tMax;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(uTlas, RAY_FLAG_NONE, 0xFF, ray);
    while (q.Proceed()) { }
    tOut   = tMax;
    triOut = -1;
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return -1;
    int inst = int(q.CommittedInstanceID());
    tOut   = q.CommittedRayT();
    triOut = giInsts[inst].offsets.y + int(q.CommittedPrimitiveIndex());
    return inst;
}

// Any-hit (sun / local-light occlusion at the hit): the first opaque hit ends the query.
bool giSceneAnyHit(float3 o, float3 d, float tMin, float tMax)
{
    RayDesc ray;
    ray.Origin    = o;
    ray.Direction = d;
    ray.TMin      = tMin;
    ray.TMax      = tMax;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
             RAY_FLAG_FORCE_OPAQUE |
             RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(uTlas, RAY_FLAG_NONE, 0xFF, ray);
    while (q.Proceed()) { }
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}
// World-space geometric normal of triangle `tri` on instance `inst`, facing
// AGAINST the incoming ray. The BVH triangles are object space, so the normal
// moves with the inverse-transpose of object->world, and invTransform IS
// world->object: transpose(M) * n == mul(n, M) in HLSL's row-vector form.
float3 giHitNormal(int inst, int tri, float3 rayDir)
{
    GiTri t = giTris[tri];
    float3 nL = cross(t.v1.xyz - t.v0.xyz, t.v2.xyz - t.v0.xyz);
    float3 nW = mul(nL, (float3x3)giInsts[inst].invTransform);
    float len = length(nW);
    if (len < 1e-12) return -rayDir;
    nW /= len;
    return (dot(nW, rayDir) > 0.0) ? -nW : nW;
}

// Where on its mesh a hit lies: the material (index into giMats), the triangle's packed UV at the hit and the
// UV area one square metre covers (for the mip). HE::packGiTriangleAttributes wrote the .w lanes; an instance's
// offsets.z = first material | count << 24, negative when one of them has holes. Mirrors the GL, Vulkan and Metal
// kernels line for line.
struct GiHitUv { int mat; float2 uv; float uvArea; };
GiHitUv giHitUv(int inst, int tri, float3 hitPos)
{
    GiTri t = giTris[tri];
    float3x3 toObj = (float3x3)giInsts[inst].invTransform;
    uint3  w  = uint3(asuint(t.v0.w), asuint(t.v1.w), asuint(t.v2.w));
    float2 a  = float2(float(w.x >> 16u), float(w.x & 0x3FFFu)) / 16383.0;
    float2 b  = float2(float(w.y >> 16u), float(w.y & 0x3FFFu)) / 16383.0;
    float2 c  = float2(float(w.z >> 16u), float(w.z & 0x3FFFu)) / 16383.0;
    int slot  = int(((w.x >> 14u) & 3u) | (((w.y >> 14u) & 3u) << 2u) | (((w.z >> 14u) & 3u) << 4u));
    float3 e1 = t.v1.xyz - t.v0.xyz, e2 = t.v2.xyz - t.v0.xyz;
    float3 n  = cross(e1, e2);
    float3 p  = mul(giInsts[inst].invTransform, float4(hitPos, 1.0)).xyz - t.v0.xyz;
    float  nn = max(dot(n, n), 1e-20);
    float  u  = dot(cross(p, e2), n) / nn;
    float  v  = dot(cross(e1, p), n) / nn;
    GiHitUv h;
    int run  = giInsts[inst].offsets.z;
    h.mat    = (run & 0xFFFFFF) + min(slot, max(((run >> 24) & 127) - 1, 0));
    h.uv     = a + (b - a) * u + (c - a) * v;
    float area = length(mul(n, toObj)) / max(abs(determinant(toObj)), 1e-20); // the triangle in world space, twice
    h.uvArea = abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) / max(area, 1e-12);
    return h;
}

// One texture of a material at that place. `code` = channel (0 rgb, 1..4 one lane) + 8 for the mean; `footprint` =
// metres the reflected pixel covers there.
float4 giTile(float layer, float4 xf, float code, GiHitUv h, float footprint)
{
    int   ch  = int(code + 0.5);
    float lod = (ch >= 8) ? 8.0
              : clamp(0.5 * log2(max(h.uvArea * abs(xf.x * xf.y) * 65536.0 * footprint * footprint, 1e-9)), 0.0, 8.0);
    float4 s  = uGiTiles.SampleLevel(uWrapSamp, float3(h.uv * xf.xy + xf.zw, layer), lod);
    ch = ch & 7;
    return (ch == 0) ? s : (ch == 1) ? s.xxxx : (ch == 2) ? s.yyyy : (ch == 3) ? s.zzzz : s.wwww;
}

// Has the material a hole where the traced ray meets this triangle: Masked and below its cutoff (leaves on cards)?
bool giHoleAt(int inst, int tri, float t)
{
    GiHitUv h = giHitUv(inst, tri, gRayO + gRayD * t);
    GiMat   m = giMats[h.mat];
    return m.mask.z > 0.0 && giTile(m.mask.w, m.maskUv, m.misc.x, h, gPixel.y + gPixel.x * t).x * m.mask.x + m.mask.y < m.mask.z;
}

// The closest hit that is not a hole: the query starts again behind each. `pixel` = metres one pixel covers per metre
// of ray, `pixel0` = at its start.
int giSceneVisibleHitTri(float3 o, float3 d, float tMin, float tMax, float pixel, float pixel0,
                         out float tOut, out int triOut, out GiHitUv hit)
{
    gRayO = o; gRayD = d; gPixel = float2(pixel, pixel0);
    hit.mat = 0; hit.uv = float2(0.0, 0.0); hit.uvArea = 0.0;
    [loop] for (int i = 0; i < 12; ++i)
    {
        int inst = giSceneClosestHitTri(o, d, tMin, tMax, tOut, triOut);
        if (inst < 0) return -1;
        hit = giHitUv(inst, triOut, o + d * tOut);
        if (giInsts[inst].offsets.z >= 0 || !giHoleAt(inst, triOut, tOut)) return inst;
        tMin = tOut + max(1e-3, tOut * 1e-5);
    }
    return -1;
}

float hfBilinear(float2 tp)
{
    float2 f  = clamp(tp, 0.0, uHfParams.z);
    int2   i0 = int2(floor(f));
    int2   i1 = min(i0 + 1, int2(uHfParams.zz));
    float2 w  = f - float2(i0);
    return lerp(lerp(uHf.Load(int3(i0.x, i0.y, 0)), uHf.Load(int3(i1.x, i0.y, 0)), w.x),
                lerp(uHf.Load(int3(i0.x, i1.y, 0)), uHf.Load(int3(i1.x, i1.y, 0)), w.x), w.y);
}

// Where the ray meets the tile landscape's ground, if it does before tMax: the march of the shadow kernels'
// hfAnyHit (kGiHeightfieldHLSL), which stops at the first crossing, the closest one (a height field has no
// overhangs). The normal comes from the field's slope there. Mirrors kGiHeightfieldGLSL's hfClosestHit.
bool hfClosestHit(float3 o, float3 d, float tMin, float tMax, out float tOut, out float3 nOut)
{
    tOut = tMax;
    nOut = float3(0.0, 1.0, 0.0);
    if (uHfParams.w < 0.5) return false;
    float3 oL = mul(uHfWorldToLocal, float4(o, 1.0)).xyz;
    float3 dL = mul((float3x3)uHfWorldToLocal, d);
    float2 texPerLocal = uHfParams.xy * uHfParams.z;           // local XZ -> texels
    float2 tp0 = (oL.xz * uHfParams.xy + 0.5) * uHfParams.z;
    float2 tpd = dL.xz * texPerLocal;                          // texels per unit t
    float  texLen = max(length(tpd), 1e-6);
    // The part of the ray over the clipmap and below its highest point.
    float2 inv = 1.0 / (abs(tpd) + 1e-9) * sign(tpd + 1e-12);
    float2 ta  = (0.0 - tp0) * inv, tb = (uHfParams.z - tp0) * inv;
    float2 tlo = min(ta, tb), thi = max(ta, tb);
    float t0 = max(tMin, max(tlo.x, tlo.y));
    float t1 = min(tMax, min(thi.x, thi.y));
    if (abs(dL.y) > 1e-9)
    {
        float tH = (uHfParams2.y - oL.y) / dL.y;
        if (dL.y < 0.0) t0 = max(t0, tH); else t1 = min(t1, tH);
    }
    else if (oL.y > uHfParams2.y) return false;
    if (t0 >= t1) return false;
    // A receiver on the drawn (coarser) ground can lie a little under the exact field: no hit on its own ground.
    float hS   = hfBilinear(tp0 + tpd * t0);
    float yS   = oL.y + dL.y * t0;
    float lift = (hS - yS) < 8.0 ? max(0.0, hS + 0.15 - yS) : 0.0;
    int   topLvl = int(uHfParams2.x);
    int   lvl    = min(2, topLvl);
    float t      = t0;
    int   steps  = int(uHfParams2.w);
    [loop] for (int it = 0; it < steps; ++it)
    {
        if (t >= t1) return false;
        float2 tp = tp0 + tpd * t;
        float  y  = oL.y + dL.y * t + lift;
        int2   cell = min(int2(floor(tp)) >> lvl, max(1, (int(uHfParams.z) + 1) >> lvl) - 1);
        float  m  = uHf.Load(int3(cell, lvl));
        float  dt = 0.5 * float(1 << lvl) / texLen;
        if (min(y, y + dL.y * dt) > m + 0.02) { t += dt; lvl = min(lvl + 1, topLvl); }
        else if (lvl > 0) lvl -= 1;
        else if (y >= hfBilinear(tp) - 0.02) t += 0.5 / texLen;
        else
        {
            tOut = t;
            nOut = normalize(float3((hfBilinear(tp - float2(1.0, 0.0)) - hfBilinear(tp + float2(1.0, 0.0))) * 0.5 * texPerLocal.x, 1.0,
                                    (hfBilinear(tp - float2(0.0, 1.0)) - hfBilinear(tp + float2(0.0, 1.0))) * 0.5 * texPerLocal.y));
            return true;
        }
    }
    return false;
}

// SYNC: the scene shader's giOctEncode / sampleDDGIIrradiance (the sampled
// variant WITH the Chebyshev visibility test) and the GL kernel's copy. Pinned
// by the "DDGI probe sampling on the shading side" subcase of test_culling.cpp.
float2 giOctEncode(float3 n)
{
    float2 p = n.xy * (1.0 / (abs(n.x) + abs(n.y) + abs(n.z)));
    float2 signP = float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return (n.z <= 0.0) ? ((1.0 - abs(p.yx)) * signP) : p;
}

float3 sampleDDGIIrradiance(float3 P, float3 N)
{
    int gx = int(uGridCounts.x), gy = int(uGridCounts.y), gz = int(uGridCounts.z);
    if (gx <= 0 || gy <= 0 || gz <= 0) return float3(0.0, 0.0, 0.0);
    int probesPerRow = max(1, int(uGridCounts.w));
    int probeRows    = int(ceil(float(gx * gy * gz) / float(probesPerRow)));
    float2 atlasSizeTexels = float2(float(probesPerRow), float(probeRows)) * float(kOctSize);
    float spacing = max(uGridOrigin.w, 1e-4);

    float3 gridSpace = (P - uGridOrigin.xyz) / spacing;
    float3 base      = floor(gridSpace);
    float3 fracP     = gridSpace - base;

    float3 sumColor  = float3(0.0, 0.0, 0.0);
    float  sumWeight = 0.0;
    for (int i = 0; i < 8; ++i)
    {
        float3 offs = float3(float(i & 1), float((i >> 1) & 1), float((i >> 2) & 1));
        float3 cell = base + offs;
        if (any(cell < 0.0) || cell.x >= float(gx) || cell.y >= float(gy) || cell.z >= float(gz))
            continue;
        int probeIndex = int(cell.x) + int(cell.y) * gx + int(cell.z) * gx * gy;

        float3 trilinear = lerp(1.0 - fracP, fracP, offs);
        float weight = trilinear.x * trilinear.y * trilinear.z;
        if (weight <= 1e-5) continue;

        float3 probePos   = uGridOrigin.xyz + cell * spacing;
        float3 toProbe    = probePos - P;
        float  dist       = max(length(toProbe), 1e-4);
        float3 dirToProbe = toProbe / dist;

        weight *= max(0.05, dot(N, dirToProbe) * 0.5 + 0.5);

        float2 tileOrigin = float2(float(probeIndex % probesPerRow),
                                   float(probeIndex / probesPerRow)) * float(kOctSize);

        float2 visUV = (tileOrigin + (giOctEncode(-dirToProbe) * 0.5 + 0.5) * float(kOctSize)) / atlasSizeTexels;
        float2 visSample = uGIVis.SampleLevel(uLinSamp, visUV, 0).rg;
        float mean = visSample.x, mean2 = visSample.y;
        float variance = abs(mean2 - mean * mean);
        float chebyshev = 1.0;
        if (dist > mean)
        {
            float d = dist - mean;
            chebyshev = variance / (variance + d * d);
            chebyshev = chebyshev * chebyshev * chebyshev;
        }
        weight *= max(chebyshev, 0.05);

        float2 irrUV = (tileOrigin + (giOctEncode(N) * 0.5 + 0.5) * float(kOctSize)) / atlasSizeTexels;
        sumColor  += uGIIrr.SampleLevel(uLinSamp, irrUV, 0).rgb * weight;
        sumWeight += weight;
    }
    return sumColor / max(sumWeight, 1e-4);
}

// SYNC: the same hash/cone pair as kGiShadowCSHLSL (a separate compilation unit).
uint3 giPcg3d(uint3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v;
}
float2 giHash2(uint2 gid, float seed)
{
    uint3 h = giPcg3d(uint3(gid, 0u));
    return frac(float2(h.xy >> 8u) * (1.0 / 16777216.0) + seed * float2(0.7548776662, 0.5698402910));
}
float3 giConeSample(float3 L, float angleRad, float2 xi)
{
    float3 up = (abs(L.y) < 0.99) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 T  = normalize(cross(up, L));
    float3 B  = cross(L, T);
    float r   = sin(angleRad) * sqrt(xi.x);
    float phi = 6.28318530718 * xi.y;
    return normalize(L + T * (r * cos(phi)) + B * (r * sin(phi)));
}

[numthreads(8, 8, 1)]
void main(uint3 gid3 : SV_DispatchThreadID)
{
    uint2 gid = gid3.xy;
    if (float(gid.x) >= uFrame.y || float(gid.y) >= uFrame.z) return;
    int2 px = int2(gid);

    // The result has the prepass' size, so the receiver is a plain texel fetch.
    float4 pv = uGPos.Load(int3(px, 0));
    // Background, or a receiver too rough to show a traced reflection: confidence
    // 0 means the composite keeps the sky-cube term, the right answer for both.
    if (pv.a < 0.5) { uOut[px] = float4(0.0, 0.0, 0.0, 0.0); return; }
    float4 nm    = uGNorm.Load(int3(px, 0));
    float  rough = nm.a;
    if (rough > uReflParams.y) { uOut[px] = float4(0.0, 0.0, 0.0, 0.0); return; }

    float3 N = nm.xyz; // already normalized by kGiGBufPS before it writes uGNorm
    float3 V = normalize(uCamPos.xyz - pv.xyz);
    float3 R = reflect(-V, N);
    // Near-mirrors keep ONE deterministic ray (a cone narrower than a pixel would
    // only dither the silhouette); rougher receivers spend the tier's rays.
    float coneW = (uFrame.w > 0.5 && rough > 0.08) ? rough * 0.5 : 0.0;
    int   rays  = (coneW > 1e-3) ? clamp(int(uRays.x), 1, 8) : 1;
    // Normal-offset origin + a min-t, the same self-intersection guards the
    // shadow kernel uses.
    float3 origin = pv.xyz + N * 0.05;

    float3 outRadiance = float3(0.0, 0.0, 0.0);
    float  outConf     = 0.0;
    [loop] for (int sIdx = 0; sIdx < rays; ++sIdx)
    {
        float3 Rs = R;
        if (coneW > 1e-3)
        {
            // The sample index goes into the hashed pixel id, not the seed: every
            // sample gets its own per-pixel offset under the same R2 frame step.
            float2 xi = giHash2(gid + uint2(0u, uint(sIdx) * 65536u), uFrame.x);
            Rs = giConeSample(R, coneW, float2((float(sIdx) + xi.x) / float(rays), xi.y));
            if (dot(Rs, N) <= 0.0) Rs = R;
        }

        float dist; int tri; GiHitUv hit;
        float camDist = length(pv.xyz - uCamPos.xyz);
        int hitInst = giSceneVisibleHitTri(origin, Rs, 0.02, max(uReflParams.x, 1.0), uRays.w, camDist * uRays.w, dist, tri, hit);
        // The tile landscape, no farther than the mesh that was hit.
        float hfT; float3 hfN;
        bool ground = hfClosestHit(origin, Rs, 0.02, (hitInst >= 0) ? dist : max(uReflParams.x, 1.0), hfT, hfN);
        if (ground) { hitInst = 0; dist = hfT; hit.mat = int(uGround.y); hit.uv = float2(0.0, 0.0); hit.uvArea = 0.0; }
        if (hitInst < 0)
        {
            // Miss -> the sky. With the bake it is a full sample (the receiver's confidence, like a hit at close range)
            // carrying the REAL sky, so a mirror shows clouds and a part-miss glossy lobe averages hit and sky; without it
            // nothing is added and the composite keeps the cloudless analytic cube. Mirrors the GL, Metal and Vulkan kernels.
            if (uRays.z > 0.5)
            {
                outRadiance += uSkyRefl.SampleLevel(uLinSamp, Rs, 0).rgb;
                outConf     += 1.0;
            }
            continue;
        }

        float3 hitPos = origin + Rs * dist;
        float3 hitN;
        float3 tint = float3(1.0, 1.0, 1.0);
        if (ground) hitN = hfN;
        else { hitN = giHitNormal(hitInst, tri, Rs); tint = giInsts[hitInst].baseColor.rgb; }
        // The material at this point, with its textures. The mip follows what one SCREEN pixel covers there, seen
        // through the mirror (as the landscape's page mip below), widened by the lobe; 1 / cos stretches it one way
        // only, so half of it (the square root) goes into a mip that is the same in both.
        GiMat  mat    = giMats[hit.mat];
        float  cover  = (camDist + dist) * uRays.w / sqrt(max(abs(dot(Rs, hitN)), 0.1)) + dist * rough * rough;
        float3 albedo = mat.baseAdd.rgb;
        if (mat.base.w >= 0.0) albedo += giTile(mat.base.w, mat.baseUv, mat.baseAdd.w, hit, cover).rgb * mat.base.rgb;
        albedo = max(albedo, float3(0.0, 0.0, 0.0)) * tint; // the object's own tint
        // Landscape hit: the colour at THIS point instead of one flat colour for the whole terrain. A landscape is
        // a heightfield over an axis-aligned local rect whose mesh UVs are linear in it, so the hit POSITION
        // recovers the UV (no per-vertex UV in the BVH). An auto landscape (cfg.w < 0) has no paint: its colour
        // follows the hit's slope and height (hitN faces the ray). Mirrors the GL, Metal and Vulkan kernels.
        {
            int li = ground ? int(uGround.x + 0.5) - 1 : int(giInsts[hitInst].baseColor.a + 0.5) - 1;
            // No GetDimensions() bound here (dropped): undefined on a root-bound StructuredBuffer per the D3D12
            // spec — no size travels with a root SRV. It was returning a count smaller than giLandsCpu.size() with
            // >= 2 landscapes, silently discarding every hit on landscape index >= 1 (found while bringing up the
            // RVT page read below — two landscapes in the witness tripped it; not RVT-specific). giLandsCpu/
            // giLandSB are rebuilt together every frame, so li < 4 already bounds a valid index into whatever is
            // actually there.
            if (li >= 0 && li < 4)
            {
                GiLand L = giLands[li];
                // Metres one SCREEN pixel covers at the hit, seen through the mirror (uRays.w = radians per screen
                // pixel from the real projection/output height, NOT the trace's own resolution; widened by the lobe,
                // GGX alpha = roughness^2 — a mirror adds nothing): the RVT mip the rasterizer would pick for that
                // ground seen directly. Mirrors the Metal kernel's footprint line for line.
                float footprint = (length(pv.xyz - uCamPos.xyz) + dist) * uRays.w * giRvtStretch(Rs, hitN)
                                + dist * rough * rough;
                float3 rvtAlbedo;
                if (giRvtAlbedo(L, li, hitPos, footprint, rvtAlbedo))
                    albedo = rvtAlbedo;
                else if (L.cfg.w < -0.5)
                    albedo = giAutoLandAlbedo(L, hitPos, hitN);
                else if (int(L.cfg.w) > 0)
                {
                    float3 lp  = mul(L.worldToLocal, float4(hitPos, 1.0)).xyz;
                    float2 luv = (float2(lp.x, lp.z) * L.cfg.xy + 0.5) * L.cfg.z;
                    float4 lw  = (li == 0) ? uLandW0.SampleLevel(uLinSamp, luv, 0)
                               : (li == 1) ? uLandW1.SampleLevel(uLinSamp, luv, 0)
                               : (li == 2) ? uLandW2.SampleLevel(uLinSamp, luv, 0)
                                           : uLandW3.SampleLevel(uLinSamp, luv, 0);
                    float3 lsum = float3(0.0, 0.0, 0.0);
                    float  wsum = 0.0;
                    int layers = int(L.cfg.w);
                    for (int k = 0; k < layers && k < 4; ++k)
                    {
                        if (lw[k] <= 0.0) continue;
                        lsum += L.layer[k].rgb * lw[k];
                        wsum += lw[k];
                    }
                    albedo = (wsum > 1e-4) ? lsum / wsum : L.layer[0].rgb;
                }
            }
        }

        // Hit shading: emissive first (a glowing object shows in a mirror even
        // unlit; the probe field deliberately does not carry it), then the sun,
        // the local lights and the probe field.
        float3 radiance = mat.emisAdd.rgb;
        if (mat.emis.w >= 0.0) radiance += giTile(mat.emis.w, mat.emisUv, mat.emisAdd.w, hit, cover).rgb * mat.emis.rgb;
        radiance = max(radiance, float3(0.0, 0.0, 0.0));
        float ndl = max(dot(hitN, uSunDir.xyz), 0.0);
        if (ndl > 0.0 && dot(uSunColor.rgb, float3(1.0, 1.0, 1.0)) > 1e-5)
        {
            if (giSceneAnyHit(hitPos + hitN * 0.05, uSunDir.xyz, 0.02, 10000.0)) ndl = 0.0;
            radiance += albedo * uSunColor.rgb * ndl;
        }
        int lightCount = int(uSunDir.w);
        for (int i = 0; i < lightCount; ++i)
        {
            float3 toL = uLightPosRange[i].xyz - hitPos;
            float d  = max(length(toL), 1e-4);
            float range = max(uLightPosRange[i].w, 1e-4);
            if (d >= range) continue;
            float3 L = toL / d;
            float ndl2 = max(dot(hitN, L), 0.0);
            if (ndl2 <= 0.0) continue;
            float atten = 1.0 - d / range;
            atten *= atten;
            if (uLightColorType[i].w > 1.5)
            {
                float c       = dot(-L, normalize(uLightDirCos[i].xyz));
                float cosCone = uLightDirCos[i].w;
                atten *= smoothstep(cosCone, lerp(cosCone, 1.0, 0.2), c);
            }
            if (atten <= 0.0) continue;
            if (giSceneAnyHit(hitPos + hitN * 0.05, L, 0.02, max(d - 0.1, 0.02))) continue;
            radiance += albedo * uLightColorType[i].rgb * ndl2 * atten;
        }
        // Indirect: the probe field at the hit, what makes this reflection
        // "GI-based" rather than a second, differently lit scene. Only when the
        // atlases are filled; the flat floor is added either way.
        if (uReflParams.w > 0.5)
            radiance += albedo * sampleDDGIIrradiance(hitPos, hitN) * uReflParams.z;
        radiance += albedo * uAmbient.rgb;

        // Confidence fades toward the ray's far end (probe grid ends, geometry
        // outside the BVH): fading into the sky term is the graceful failure.
        float conf = 1.0 - smoothstep(uReflParams.x * 0.75, uReflParams.x, dist);
        outRadiance += radiance;
        outConf     += conf;
    }
    // Averaged over the rays traced: a missed sample adds nothing to either, so a
    // lobe half off the geometry gets a proportionally lower confidence.
    uOut[px] = float4(outRadiance / float(rays), outConf / float(rays));
}
