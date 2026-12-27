#pragma once
// Cluster LOD, the selection on D3D11 and D3D12 (HE_D3D11 defined on the former): the twin, stage by stage, of
// shaders/cluster_select.comp, whose head says what the stages do. The two differ in where the draws go: D3D12 writes
// 32-byte records {VA of the instance's slot, DrawIndexed} for ExecuteIndirect, D3D11 the five words of DrawIndexedInstanced.
// The instance's matrices of a view are written here too (`slots`), so a cluster draw needs nothing from the instance cull.
static const char* kClusterSelectHLSL = R"HLSL(
struct GpuInstance
{
    float4 world0; float4 world1; float4 world2;
    float4 prev0;  float4 prev1;  float4 prev2;
    float3 boundsMin; uint meshId;
    float3 boundsMax; uint materialId;
    uint   flags; int paramIndex; uint sectionFirst; uint sectionCountAnchor;
};
struct HeCluster   // HE::ClusterArena's record, 80 bytes
{
    float4 cull; float4 self; float4 parent;
    float selfError; float parentError; uint firstIndex; uint triangles;
    uint   section; uint miss; uint page; uint level;
};
struct HeNode { float4 cull; float4 self; float4 finer; float selfError; float finerError; uint first; uint count; };   // HE::ClusterArena's node record, 64 bytes
struct Work { uint instance; uint nodeFirst; uint nodeCount; uint slotBase; uint ordinal; uint sections; uint pad0; uint pad1; };
struct View { float4 planes[6]; float4 camPos; float4 lod; column_major float4x4 raster; };   // lod: x pixels per unit at distance 1, y threshold, z nearest, w 1 = orthographic
struct M44  { column_major float4x4 m; };
struct Slot { column_major float4x4 mvp; column_major float4x4 model; };
StructuredBuffer<GpuInstance> inst     : register(t0);
StructuredBuffer<Work>        works    : register(t1);
StructuredBuffer<HeCluster>   cl       : register(t2);
StructuredBuffer<HeNode>      node     : register(t3);
StructuredBuffer<View>        views    : register(t4);
StructuredBuffer<uint4>       slotInfo : register(t5);   // per slot: first row, the section's coarsest run (first index, count)
StructuredBuffer<M44>         clips    : register(t6);   // two per view
Texture2D<float>              hiz      : register(t7);   // the pyramid of the camera's occluders (hizLevels 0: none)
RWStructuredBuffer<uint>      stat     : register(u0);   // cluster_select.comp's counters, page feedback from [8] on
RWByteAddressBuffer           args     : register(u1);   // the dispatches of stages 1, 2, 3 and 5
RWStructuredBuffer<uint2>     list     : register(u2);
RWStructuredBuffer<uint>      rows     : register(u3);
RWByteAddressBuffer           cmds     : register(u4);   // per (view, row): D3D12 32 bytes {slot VA, DrawIndexed}, D3D11 its five draw words
RWByteAddressBuffer           pool     : register(u5);   // the arena's indices, then the frame's runs from dynBase on
RWStructuredBuffer<uint>      poolClu  : register(u6);   // the Clusters / Cluster LOD views: each dynamic pool triangle's cluster
RWStructuredBuffer<Slot>      slots    : register(u7);   // per (view, work): the instance's matrices, read by every draw of its rows
cbuffer Dims : register(b0)
{
    uint stage; uint nWorks; uint nViews; uint rowTotal; uint poolCap; uint dynBase; uint fbWords; uint debugClu;
    uint hizW; uint hizH; uint hizLevels; uint capN; uint capG; uint capC; uint slotsLo; uint slotsHi;
};

static const uint kFull = 0x80000000u;

float clusterErr(float3 c, float r, float e, float scale, View v)
{
    if (e >= 1.0e38) return 3.0e38;   // a group never replaced (its error is FLT_MAX)
    if (v.lod.w > 0.5) return e * scale * v.lod.x;   // an orthographic sun cascade: x its texels per unit (step 15 A2)
    return e * scale / max(length(c - v.camPos.xyz) - r * scale, v.lod.z) * v.lod.x;
}

float4x4 modelOf(uint i) { return float4x4(inst[i].world0, inst[i].world1, inst[i].world2, float4(0, 0, 0, 1)); }
float scaleOf(float4x4 m)
{
    return max(length(float3(m._11, m._21, m._31)), max(length(float3(m._12, m._22, m._32)), length(float3(m._13, m._23, m._33))));
}

bool sphereInside(float3 c, float r, View v)
{
    for (uint p = 0u; p < 6u; ++p)
        if (dot(v.planes[p].xyz, c) + v.planes[p].w < -r) return false;
    return true;
}

// The box's nearest depth (reversed z) against the pyramid's farthest over its screen rectangle, a pixel of margin around it.
bool hizVisible(float3 lo, float3 hi, View v)
{
    if (hizLevels == 0u) return true;
    float2 nlo = 1e30, nhi = -1e30;
    float zNear = 0.0;
    for (uint k = 0u; k < 8u; ++k)
    {
        const float4 p = mul(v.raster, float4((k & 1u) != 0u ? hi.x : lo.x, (k & 2u) != 0u ? hi.y : lo.y, (k & 4u) != 0u ? hi.z : lo.z, 1.0));
        if (p.w <= 1e-5) return true;
        const float3 n = p.xyz / p.w;
        nlo = min(nlo, n.xy); nhi = max(nhi, n.xy); zNear = max(zNear, n.z);
    }
    const float2 size = float2(hizW, hizH);
    const float2 p0 = clamp(float2(nlo.x * 0.5 + 0.5, 0.5 - nhi.y * 0.5) * size - 1.0, 0.0, size);
    const float2 p1 = clamp(float2(nhi.x * 0.5 + 0.5, 0.5 - nlo.y * 0.5) * size + 1.0, 0.0, size);
    const float ext = max(p1.x - p0.x, p1.y - p0.y);
    const uint  L   = min(ext <= 1.0 ? 0u : uint(ceil(log2(ext))), hizLevels - 1u);
    const uint2 dim = uint2(max(hizW >> L, 1u), max(hizH >> L, 1u));
    const uint2 t0  = min(uint2(p0) >> L, dim - 1u);
    const uint2 t1  = min(uint2(min(p1, size - 1.0)) >> L, dim - 1u);
    float farthest = 1.0;   // the rectangle spans at most 2 x 2 texels of its level
    for (uint y = 0u; y < 2u; ++y)
        for (uint x = 0u; x < 2u; ++x) farthest = min(farthest, hiz.Load(int3(min(t0 + uint2(x, y), t1), L)));
    return zNear >= farthest;
}

bool nodeKept(HeNode n, float4x4 model, float scale, View v)
{
    if (clusterErr(mul(model, float4(n.self.xyz, 1.0)).xyz, n.self.w, n.selfError, scale, v) <= v.lod.y) return false;
    if ((n.count >> 16) == 0u)
    {
        const float d = length(mul(model, float4(n.finer.xyz, 1.0)).xyz - v.camPos.xyz) + n.finer.w * scale;
        const float low = n.finerError * scale * v.lod.x * (v.lod.w > 0.5 ? 1.0 : 1.0 / max(d, v.lod.z));
        if (low > v.lod.y) return false;
    }
    const float3 c = mul(model, float4(n.cull.xyz, 1.0)).xyz;
    const float  r = n.cull.w * scale;
    return sphereInside(c, r, v) && hizVisible(c - r, c + r, v);
}

bool selected(HeCluster c, float4x4 model, float scale, View v, out bool wantPage)
{
    wantPage = false;
    if (clusterErr(mul(model, float4(c.self.xyz, 1.0)).xyz, c.self.w, c.selfError, scale, v) <= v.lod.y) return false;
    const bool finer = c.parent.w >= 0.0
        && clusterErr(mul(model, float4(c.parent.xyz, 1.0)).xyz, c.parent.w, c.parentError, scale, v) > v.lod.y;
    const bool drawn = (c.miss & 1u) == 0u && (!finer || (c.miss & 2u) != 0u);
    if (finer && !drawn) return false;
    const float3 cc = mul(model, float4(c.cull.xyz, 1.0)).xyz;
    const float  cr = c.cull.w * scale;
    if (!sphereInside(cc, cr, v) || !hizVisible(cc - cr, cc + cr, v)) return false;
    wantPage = !finer && (c.miss & 1u) != 0u;
    return drawn;
}

uint roomOf(uint l) { return l == 0u ? capN : l == 1u ? capG : capC; }
uint baseOf(uint l) { return l == 0u ? 0u : l == 1u ? capN : capN + capG + (l - 2u) * capC; }

uint append(uint l, uint n, uint vi)
{
    const uint cap = roomOf(l), base = baseOf(l);
    uint at, was;
    InterlockedAdd(stat[3u + l], n, at);
    if (at + n > cap)
    {
        rows[nViews * rowTotal * 2u + vi] = 1u;
        for (uint k = at; k < cap; ++k) list[base + k] = 0xFFFFFFFFu;   // what is left of the list holds an old frame
        if (at < cap) args.InterlockedMax(l * 12u, (cap + 63u) / 64u, was);
        return kFull;
    }
    args.InterlockedMax(l * 12u, (at + n + 63u) / 64u, was);
    return base + at;
}

void stageInstances(uint t)
{
    if (t >= nWorks * nViews) return;
    const uint vi = t / nWorks;
    const View v  = views[vi];
    const Work w  = works[t - vi * nWorks];
    const GpuInstance gi = inst[w.instance];
    Slot sl;
    const float4x4 model = modelOf(w.instance);
    sl.mvp   = mul(clips[vi * 2u].m, model);
    sl.model = mul(clips[vi * 2u + 1u].m, model);
    slots[t] = sl;
    rows[nViews * rowTotal * 2u + t] = 0u;
    for (uint s = 0u; s < w.sections; ++s)
    {
        const uint row = vi * rowTotal + slotInfo[w.slotBase + s].x + w.ordinal;
        rows[row * 2u] = 0u; rows[row * 2u + 1u] = 0u;
    }
    bool vis = true;
    if ((gi.flags & 4u) != 0u)   // kInstBoundsValid
    {
        const float3 c = (gi.boundsMin + gi.boundsMax) * 0.5, e = (gi.boundsMax - gi.boundsMin) * 0.5;
        for (uint p = 0u; p < 6u; ++p)
            vis = vis && dot(v.planes[p].xyz, c) + v.planes[p].w >= -dot(e, abs(v.planes[p].xyz));
        if (vis) vis = hizVisible(gi.boundsMin, gi.boundsMax, v);
    }
    if (!vis) return;
    const uint at = append(0u, w.nodeCount, t);
    if (at == kFull) return;
    for (uint k = 0u; k < w.nodeCount; ++k) list[at + k] = uint2(t, w.nodeFirst + k);
}

void stageRows(uint t)
{
    if (t >= nWorks * nViews) return;
    const uint vi = t / nWorks;
    const Work w  = works[t - vi * nWorks];
    const bool full = rows[nViews * rowTotal * 2u + t] != 0u;
    for (uint s = 0u; s < w.sections; ++s)
    {
        const uint4 si  = slotInfo[w.slotBase + s];
        const uint  row = vi * rowTotal + si.x + w.ordinal;
        const uint  tris = rows[row * 2u];
        uint drawN = tris * 3u, drawFirst = 0u, base = kFull, at, was;
        if (full) { InterlockedAdd(stat[1], 1u); drawN = si.z; drawFirst = si.y; }
        else if (tris != 0u)
        {
            InterlockedAdd(stat[0], drawN, at);
            if (at + drawN > poolCap)
            {
                InterlockedAdd(stat[1], 1u);
                drawN = si.z; drawFirst = si.y;
            }
            else
            {
                InterlockedAdd(stat[2], tris);
                base = drawFirst = dynBase + at;
            }
        }
        rows[row * 2u] = base;
#ifdef HE_D3D11
        // startInstance: the instance's slot, through a per-instance vertex stream of indices (SV_InstanceID leaves it out).
        cmds.Store4(row * 20u, uint4(drawN, 1u, drawFirst, 0u));
        cmds.Store(row * 20u + 16u, t);
#else
        const uint lo = slotsLo + t * 128u, hi = slotsHi + (lo < slotsLo ? 1u : 0u);
        cmds.Store4(row * 32u, uint4(lo, hi, drawN, 1u));
        cmds.Store4(row * 32u + 16u, uint4(drawFirst, 0u, 0u, 0u));
#endif
    }
}

void stageCopy(uint2 e)
{
    const uint run = rows[e.x * 2u];
    if (run == kFull) return;
    const uint first = cl[e.y].firstIndex, tris = cl[e.y].triangles, n = tris * 3u;
    uint at;
    InterlockedAdd(rows[e.x * 2u + 1u], n, at);
    at += run;
    uint j;
    for (j = 0u; j < n; ++j) pool.Store((at + j) * 4u, pool.Load((first + j) * 4u));
    if (debugClu != 0u)
        for (j = 0u; j < tris; ++j) poolClu[(at - dynBase) / 3u + j] = e.y;
}

void stageNodes(uint2 e)
{
    const uint vi = e.x / nWorks;
    const Work w  = works[e.x - vi * nWorks];
    const float4x4 model = modelOf(w.instance);
    const HeNode n = node[e.y];
    if (!nodeKept(n, model, scaleOf(model), views[vi])) return;
    const uint count = n.count & 0xFFFFu;
    const uint at = append(stage, count, e.x);
    if (at == kFull) return;
    for (uint k = 0u; k < count; ++k) list[at + k] = uint2(e.x, n.first + k);
}

void stageClusters(uint2 e)
{
    const uint vi = e.x / nWorks;
    const Work w  = works[e.x - vi * nWorks];
    const float4x4 model = modelOf(w.instance);
    const HeCluster c = cl[e.y];
    bool want;
    const bool drawn = selected(c, model, scaleOf(model), views[vi], want);
    if (fbWords != 0u && (drawn || want))
    {
        const uint word = 8u + (want ? fbWords : 0u) + c.page / 32u, bit = 1u << (c.page % 32u);
        if ((stat[word] & bit) == 0u) InterlockedOr(stat[word], bit);   // most clusters find their bit set
    }
    if (!drawn) return;
    const uint at = append(3u, 1u, e.x);
    if (at == kFull) return;
    const uint row = vi * rowTotal + slotInfo[w.slotBase + c.section].x + w.ordinal;
    InterlockedAdd(rows[row * 2u], c.triangles);
    list[at] = uint2(row, e.y);
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint t = id.x;
    [branch] if (stage == 0u) { stageInstances(t); return; }
    [branch] if (stage == 4u) { stageRows(t); return; }
    const uint l = stage == 5u ? 3u : stage - 1u;
    [branch] if (t >= min(stat[3u + l], roomOf(l))) return;   // the last group runs past the list's end
    const uint2 e = list[baseOf(l) + t];
    [branch] if (stage == 5u) { stageCopy(e); return; }
    [branch] if (e.x == 0xFFFFFFFFu) return;                  // an entry of an append that found no room for all of its own
    [branch] if (stage < 3u) stageNodes(e); else stageClusters(e);
}
)HLSL";
