// The ray tracing scene of the Vulkan GI kernels, #included by gi_shadow.comp, gi_probe.comp and gi_refl.comp behind
// their own uniforms: how a ray finds its triangle, what it meets there, and the ground without a mesh. Each kernel is
// compiled twice, as itself and with GI_HW_RT as its *_hw.comp.spv (ray query over the TLAS); that decides here.
//
// A kernel defines before the #include:
//   GI_INSTANCE_COUNT                               the instances in giInsts (their tree lies behind them)
//   GI_BIND_MATS / _TILES / _HF / _TLAS             binding numbers of the four resources below (0..2 are taken)
// and has uHfWorldToLocal, uHfParams, uHfParams2 in its uniform block.
//
// Mirrors kGiTraversalHLSL + kGiHeightfieldHLSL (HlslSources.h) and the GL and Metal copies line for line. The
// traversal mirrors GiBvh.cpp::giBvhIntersect() (tests/test_gi_bvh.cpp). Ints travel as float bit patterns in vec4
// rows (floatBitsToInt) so the std430 layout is driver-proof.
struct GiNode { vec4 d0; vec4 d1; }; // d0.xyz bmin, d0.w leftFirst (int bits), d1.xyz bmax, d1.w triCount (int bits)
struct GiTri  { vec4 v0; vec4 v1; vec4 v2; };
// offsets.x = nodeOffset, .y = triOffset, .z = the object's run in giMats (see giHitUv). baseColor: the mean colour a
// probe ray bounces; in the reflections' copy rgb = the object's tint, a = its landscape index + 1 (0 = none).
struct GiInst { mat4 invTransform; vec4 baseColor; ivec4 offsets; };
layout(std430, set = 0, binding = 0) readonly buffer GiNodes { GiNode giNodes[]; };
layout(std430, set = 0, binding = 1) readonly buffer GiTris  { GiTri  giTris[];  };
layout(std430, set = 0, binding = 2) readonly buffer GiInsts { GiInst giInsts[]; };
// What a hit shows: the materials of the ray tracing scene and their textures (HE::GiMaterialGpu and
// HE::GiSurfaceTable, GiSurfaceTable.h). A colour = tile(uv * xf.xy + xf.zw)[channel] * mul + add.
struct GiMat { vec4 base; vec4 baseUv; vec4 baseAdd; vec4 emis; vec4 emisUv; vec4 emisAdd; vec4 mask; vec4 maskUv; vec4 misc; };
layout(std430, set = 0, binding = GI_BIND_MATS) readonly buffer GiMats { GiMat giMats[]; };
layout(set = 0, binding = GI_BIND_TILES) uniform sampler2DArray uGiTiles; // 256 x 256 sRGB with 9 mips, trilinear + wrap, one layer per texture
// The ground's heights: R32F, the mips a conservative max pyramid (GiHeightfield.h). texelFetch only.
layout(set = 0, binding = GI_BIND_HF) uniform sampler2D uHf;
// The ray being traced, for the hole test (giHoleAt), and what a pixel covers along it: x per metre, y at its start.
vec3 gRayO = vec3(0.0), gRayD = vec3(0.0);
vec2 gPixel = vec2(0.0);
bool gFigures = true;   // do rays meet the casting figures (HE::GiSeen)? The probes' do not

// Where on its mesh a hit lies: the material (index into giMats), the triangle's packed UV at the hit and the
// UV area one square metre covers (for the mip). HE::packGiTriangleAttributes wrote the .w lanes; an instance's
// offsets.z = first material | count << 24, negative when one of them has holes. Mirrors the HLSL, GL and Metal
// kernels line for line.
struct GiHitUv { int mat; vec2 uv; float uvArea; };
GiHitUv giHitUv(int inst, int tri, vec3 hitPos)
{
    GiTri t = giTris[tri];
    mat3 toObj = mat3(giInsts[inst].invTransform);
    uvec3 w = uvec3(floatBitsToUint(t.v0.w), floatBitsToUint(t.v1.w), floatBitsToUint(t.v2.w));
    vec2 a  = vec2(float(w.x >> 16u), float(w.x & 0x3FFFu)) / 16383.0;
    vec2 b  = vec2(float(w.y >> 16u), float(w.y & 0x3FFFu)) / 16383.0;
    vec2 c  = vec2(float(w.z >> 16u), float(w.z & 0x3FFFu)) / 16383.0;
    int slot = int(((w.x >> 14u) & 3u) | (((w.y >> 14u) & 3u) << 2u) | (((w.z >> 14u) & 3u) << 4u));
    vec3 e1 = t.v1.xyz - t.v0.xyz, e2 = t.v2.xyz - t.v0.xyz;
    vec3 n  = cross(e1, e2);
    vec3 p  = (giInsts[inst].invTransform * vec4(hitPos, 1.0)).xyz - t.v0.xyz;
    float nn = max(dot(n, n), 1e-20);
    float u  = dot(cross(p, e2), n) / nn;
    float v  = dot(cross(e1, p), n) / nn;
    GiHitUv h;
    int run = giInsts[inst].offsets.z;
    h.mat   = (run & 0xFFFFFF) + min(slot, max(((run >> 24) & 127) - 1, 0));
    h.uv    = a + (b - a) * u + (c - a) * v;
    float area = length(transpose(toObj) * n) / max(abs(determinant(toObj)), 1e-20); // the triangle in world space, twice
    h.uvArea = abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) / max(area, 1e-12);
    return h;
}

// One texture of a material at that place. `code` = channel (0 rgb, 1..4 one lane) + 8 for the mean; `footprint` =
// metres the reflected pixel covers there.
vec4 giTile(float layer, vec4 xf, float code, GiHitUv h, float footprint)
{
    int   ch  = int(code + 0.5);
    float lod = (ch >= 8) ? 8.0
              : clamp(0.5 * log2(max(h.uvArea * abs(xf.x * xf.y) * 65536.0 * footprint * footprint, 1e-9)), 0.0, 8.0);
    vec4 s = textureLod(uGiTiles, vec3(h.uv * xf.xy + xf.zw, layer), lod);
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

#ifdef GI_HW_RT
#ifndef GI_CLOSEST_MASK
#define GI_CLOSEST_MASK 0x01   // what a closest-hit ray sees (HE::giInstanceMask), gi_refl.comp asks for all
#endif
layout(set = 0, binding = GI_BIND_TLAS) uniform accelerationStructureEXT uTlas; // this frame's TLAS (instance custom index = giInsts index)

// An instance is opaque (the hardware takes the hit itself) unless one of its materials has holes: then each of its
// triangles comes here as a candidate. The instances disable facing culls (the software test is two-sided).
#define GI_PROCEED(rq) \
    while (rayQueryProceedEXT(rq)) \
        if (rayQueryGetIntersectionTypeEXT(rq, false) == gl_RayQueryCandidateIntersectionTriangleEXT) \
        { \
            int ci = rayQueryGetIntersectionInstanceCustomIndexEXT(rq, false); \
            if (!giHoleAt(ci, giInsts[ci].offsets.y + rayQueryGetIntersectionPrimitiveIndexEXT(rq, false), \
                          rayQueryGetIntersectionTEXT(rq, false))) \
                rayQueryConfirmIntersectionEXT(rq); \
        }

// Closest hit over the TLAS: the instance (its giInsts index, -1 = miss) and the hit triangle's index in giTris[] (the
// instance's slice offset + the query's primitive index: the BLAS is built from that slice, in its order).
int giSceneClosestHitTri(vec3 o, vec3 d, float tMin, float tMax, out float tOut, out int triOut)
{
    gRayO = o; gRayD = d;
    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, uTlas, gl_RayFlagsNoneEXT, GI_CLOSEST_MASK, o, tMin, d, tMax);
    GI_PROCEED(rq)
    tOut   = tMax;
    triOut = -1;
    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionNoneEXT) return -1;
    int inst = rayQueryGetIntersectionInstanceCustomIndexEXT(rq, true);
    tOut   = rayQueryGetIntersectionTEXT(rq, true);
    triOut = giInsts[inst].offsets.y + rayQueryGetIntersectionPrimitiveIndexEXT(rq, true);
    return inst;
}

bool giSceneAnyHit(vec3 o, vec3 d, float tMin, float tMax)
{
    gRayO = o; gRayD = d;
    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, uTlas, gl_RayFlagsTerminateOnFirstHitEXT, gFigures ? 0x05 : 0x01, o, tMin, d, tMax);
    GI_PROCEED(rq)
    return rayQueryGetIntersectionTypeEXT(rq, true) != gl_RayQueryCommittedIntersectionNoneEXT;
}
#else
// Möller-Trumbore, both faces — mirrors GiBvh.cpp's triHit().
bool giTriHit(GiTri tri, vec3 o, vec3 d, float tMin, float tMax, out float tOut)
{
    tOut = 0.0;
    vec3 e1 = tri.v1.xyz - tri.v0.xyz;
    vec3 e2 = tri.v2.xyz - tri.v0.xyz;
    vec3 p  = cross(d, e2);
    float det = dot(e1, p);
    if (abs(det) < 1e-9) return false;
    float invDet = 1.0 / det;
    vec3 s = o - tri.v0.xyz;
    float u = dot(s, p) * invDet;
    if (u < 0.0 || u > 1.0) return false;
    vec3 q = cross(s, e1);
    float v = dot(d, q) * invDet;
    if (v < 0.0 || u + v > 1.0) return false;
    float t = dot(e2, q) * invDet;
    if (t <= tMin || t >= tMax) return false;
    tOut = t;
    return true;
}

// BLAS traversal (one instance), object-space ray — mirrors giBvhIntersect(). `triOut` = the triangle in giTris.
bool giBlasHit(int inst, vec3 o, vec3 d, float tMin, float tMax,
               bool anyHit, out float tOut, out int triOut)
{
    int  nodeOfs = giInsts[inst].offsets.x, triOfs = giInsts[inst].offsets.y;
    bool holes   = giInsts[inst].offsets.z < 0;
    tOut   = tMax;
    triOut = -1;
    vec3 invD = 1.0 / d;
    int stack[64];
    int sp = 0;
    stack[sp++] = nodeOfs;
    bool hit = false;
    float best = tMax;
    while (sp > 0)
    {
        GiNode n = giNodes[stack[--sp]];
        vec3 t0 = (n.d0.xyz - o) * invD;
        vec3 t1 = (n.d1.xyz - o) * invD;
        vec3 lo = min(t0, t1);
        vec3 hi = max(t0, t1);
        float tN = max(max(lo.x, lo.y), max(lo.z, tMin));
        float tF = min(min(hi.x, hi.y), min(hi.z, best));
        if (tN > tF) continue;
        int leftFirst = floatBitsToInt(n.d0.w);
        int triCount  = floatBitsToInt(n.d1.w);
        if (triCount > 0)
        {
            for (int i = 0; i < triCount; ++i)
            {
                int   ti = triOfs + leftFirst + i;
                float t;
                // A hole is no hit: asked here, a forest of leaf cards is one walk and not one per card.
                if (giTriHit(giTris[ti], o, d, tMin, best, t) && (!holes || !giHoleAt(inst, ti, t)))
                {
                    hit = true; best = t; tOut = t; triOut = ti;
                    if (anyHit) return true;
                }
            }
        }
        else if (sp + 2 <= 64)
        {
            stack[sp++] = nodeOfs + leftFirst;
            stack[sp++] = nodeOfs + leftFirst + 1;
        }
    }
    return hit;
}

// The tree over the instances (HE::GiInstanceTree): its nodes lie behind the instances in the same buffer, the root
// at [count]. A node holds the boxes of its two children; a child >= 0 is a node, < 0 is ~instance. Returns how many
// of them the ray meets, the farther one first in `next` (push both in order, the nearer comes off the stack first).
int giTreeHit(int node, vec3 o, vec3 invD, float tMin, float tMax, out ivec2 next)
{
    mat4  b = giInsts[node].invTransform;   // columns: min 0, max 0, min 1, max 1
    ivec2 c = giInsts[node].offsets.xy;
    vec3 a0 = (b[0].xyz - o) * invD, a1 = (b[1].xyz - o) * invD;
    vec3 b0 = (b[2].xyz - o) * invD, b1 = (b[3].xyz - o) * invD;
    vec3 la = min(a0, a1), ha = max(a0, a1), lb = min(b0, b1), hb = max(b0, b1);
    float na = max(max(la.x, la.y), max(la.z, tMin)), fa = min(min(ha.x, ha.y), min(ha.z, tMax));
    float nb = max(max(lb.x, lb.y), max(lb.z, tMin)), fb = min(min(hb.x, hb.y), min(hb.z, tMax));
    bool hitA = na <= fa, hitB = nb <= fb;
    next = (hitA && hitB) ? ((na < nb) ? c.yx : c.xy) : (hitA ? c.xx : c.yy);
    return (hitA ? 1 : 0) + (hitB ? 1 : 0);
}

// Object-space ray with UNNORMALISED direction keeps t world-comparable.
bool giSceneAnyHit(vec3 o, vec3 d, float tMin, float tMax)
{
    gRayO = o; gRayD = d;
    vec3 invD = 1.0 / d;
    int todo[32];
    int n = 0;
    if (GI_INSTANCE_COUNT > 0) todo[n++] = GI_INSTANCE_COUNT;
    while (n > 0)
    {
        int i = todo[--n];
        if (i >= 0)
        {
            ivec2 next;
            int hits = giTreeHit(i, o, invD, tMin, tMax, next);
            if (hits > 0 && n < 31) { todo[n++] = next.x; if (hits > 1) todo[n++] = next.y; }
            continue;
        }
        i = ~i;
        if (giInsts[i].offsets.w > 0 || (giInsts[i].offsets.w < 0 && !gFigures)) continue;   // HE::GiSeen: in mirrors only, or a figure
        vec3 oL = (giInsts[i].invTransform * vec4(o, 1.0)).xyz;
        vec3 dL = mat3(giInsts[i].invTransform) * d;
        float t; int tri;
        if (giBlasHit(i, oL, dL, tMin, tMax, true, t, tri))
            return true;
    }
    return false;
}

// Closest hit across all instances: the instance (-1 = miss) and the triangle in giTris.
int giSceneClosestHitTri(vec3 o, vec3 d, float tMin, float tMax, out float tOut, out int triOut)
{
    gRayO = o; gRayD = d;
    int   bestInst = -1;
    float best     = tMax;
    triOut = -1;
    vec3 invD = 1.0 / d;
    int todo[32];
    int n = 0;
    if (GI_INSTANCE_COUNT > 0) todo[n++] = GI_INSTANCE_COUNT;
    while (n > 0)
    {
        int i = todo[--n];
        if (i >= 0)
        {
            ivec2 next;
            int hits = giTreeHit(i, o, invD, tMin, best, next);
            if (hits > 0 && n < 31) { todo[n++] = next.x; if (hits > 1) todo[n++] = next.y; }
            continue;
        }
        i = ~i;
        if (giInsts[i].offsets.w < 0 && !gFigures) continue;
        vec3 oL = (giInsts[i].invTransform * vec4(o, 1.0)).xyz;
        vec3 dL = mat3(giInsts[i].invTransform) * d;
        float t; int tri;
        if (giBlasHit(i, oL, dL, tMin, best, false, t, tri))
        { best = t; bestInst = i; triOut = tri; }
    }
    tOut = best;
    return bestInst;
}
#endif

float hfBilinear(vec2 tp)
{
    vec2  f  = clamp(tp, vec2(0.0), vec2(uHfParams.z));
    ivec2 i0 = ivec2(floor(f));
    ivec2 i1 = min(i0 + 1, ivec2(int(uHfParams.z)));
    vec2  w  = f - vec2(i0);
    float h00 = texelFetch(uHf, i0, 0).r;
    float h10 = texelFetch(uHf, ivec2(i1.x, i0.y), 0).r;
    float h01 = texelFetch(uHf, ivec2(i0.x, i1.y), 0).r;
    float h11 = texelFetch(uHf, i1, 0).r;
    return mix(mix(h00, h10, w.x), mix(h01, h11, w.x), w.y);
}

// Where the ray meets the ground before tMax: the first crossing is the closest one, a height field has no overhangs.
// The normal comes from the field's slope there. A mip level is skipped when the ray stays above that cell's maximum,
// the finest level does a bilinear height test. Off (uHfParams.w == 0) it answers false.
bool hfClosestHit(vec3 o, vec3 d, float tMin, float tMax, out float tOut, out vec3 nOut)
{
    tOut = tMax;
    nOut = vec3(0.0, 1.0, 0.0);
    if (uHfParams.w < 0.5) return false;
    vec3 oL = (uHfWorldToLocal * vec4(o, 1.0)).xyz;
    vec3 dL = mat3(uHfWorldToLocal) * d;
    vec2 texPerLocal = uHfParams.xy * uHfParams.z;             // local XZ -> texels
    vec2 tp0 = (oL.xz * uHfParams.xy + 0.5) * uHfParams.z;
    vec2 tpd = dL.xz * texPerLocal;                            // texels per unit t
    float texLen = max(length(tpd), 1e-6);

    // t range inside the terrain's footprint and below its highest point.
    vec2 inv = 1.0 / (abs(tpd) + 1e-9) * sign(tpd + 1e-12);
    vec2 ta  = (vec2(0.0) - tp0) * inv, tb = (vec2(uHfParams.z) - tp0) * inv;
    vec2 tlo = min(ta, tb), thi = max(ta, tb);
    float t0 = max(tMin, max(tlo.x, tlo.y));
    float t1 = min(tMax, min(thi.x, thi.y));
    if (abs(dL.y) > 1e-9)
    {
        float tH = (uHfParams2.y - oL.y) / dL.y;
        if (dL.y < 0.0) t0 = max(t0, tH); else t1 = min(t1, tH);
    }
    else if (oL.y > uHfParams2.y) return false;
    if (t0 >= t1) return false;

    // The receiver sits on a (possibly coarser) LOD mesh that can lie a little under the exact field:
    // lift the start so a point on the ground is not its own occluder. Only as far as a LOD mesh can be
    // off, though: a start that is metres under the field is not ON the ground but below it (something
    // standing under an overhang of the height clipmap), and the ground is its occluder.
    float hS   = hfBilinear(tp0 + tpd * t0);
    float yS   = oL.y + dL.y * t0;
    float lift = (hS - yS) < 8.0 ? max(0.0, hS + 0.15 - yS) : 0.0;

    int   topLvl = int(uHfParams2.x);
    int   lvl    = min(2, topLvl);
    float t      = t0;
    int   steps  = int(uHfParams2.w);
    for (int it = 0; it < steps; ++it)
    {
        if (t >= t1) return false;
        vec2  tp   = tp0 + tpd * t;
        float y    = oL.y + dL.y * t + lift;
        ivec2 cell = min(ivec2(floor(tp)) >> lvl, ivec2(max(1, (int(uHfParams.z) + 1) >> lvl) - 1)); // the last texel of this mip
        float m    = texelFetch(uHf, cell, lvl).r;
        float dt   = 0.5 * float(1 << lvl) / texLen;
        if (min(y, y + dL.y * dt) > m + 0.02) { t += dt; lvl = min(lvl + 1, topLvl); }
        else if (lvl > 0) lvl -= 1;
        else if (y >= hfBilinear(tp) - 0.02) t += 0.5 / texLen;
        else
        {
            tOut = t;
            nOut = normalize(vec3((hfBilinear(tp - vec2(1.0, 0.0)) - hfBilinear(tp + vec2(1.0, 0.0))) * 0.5 * texPerLocal.x, 1.0,
                                  (hfBilinear(tp - vec2(0.0, 1.0)) - hfBilinear(tp + vec2(0.0, 1.0))) * 0.5 * texPerLocal.y));
            return true;
        }
    }
    return false;
}
bool hfAnyHit(vec3 o, vec3 d, float tMin, float tMax)
{
    float t; vec3 n;
    return hfClosestHit(o, d, tMin, tMax, t, n);
}
// What counts as an occluder for a ray.
#define GI_OCCLUDED(o, d, tmin, tmax) (giSceneAnyHit(o, d, tmin, tmax) || hfAnyHit(o, d, tmin, tmax))
