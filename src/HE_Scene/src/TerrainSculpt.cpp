#include "HorizonScene/TerrainSculpt.h"
#include "HorizonScene/TerrainMeshGenerator.h"
#include "HorizonScene/Components/TerrainComponent.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace TerrainSculpt
{

// Only the chunks under the rect have to be rebuilt. `dirty` is left alone:
// setting it would rebuild all 64+ of them, which is the difference between a
// brush and a regeneration. Public so a caller that edits sculptHeights
// directly outside this file's own ops (WaterLake.cpp's ground-patch restore,
// Thema 174 Schritt 14) can mark the same rect dirty the same way.
void markRegionDirty(TerrainComponent& tc, float mnX, float mnZ, float mxX, float mxZ)
{
    tc.rvtJournal.noteRect(mnX, mnZ, mxX, mxZ, TerrainComponent::RvtJournal::kHeight);   // the Runtime Virtual Texture pages under it are stale too
    if (tc.regionDirty)
    {
        tc.dirtyMinX = std::min(tc.dirtyMinX, mnX); tc.dirtyMaxX = std::max(tc.dirtyMaxX, mxX);
        tc.dirtyMinZ = std::min(tc.dirtyMinZ, mnZ); tc.dirtyMaxZ = std::max(tc.dirtyMaxZ, mxZ);
    }
    else
    {
        tc.dirtyMinX = mnX; tc.dirtyMaxX = mxX;
        tc.dirtyMinZ = mnZ; tc.dirtyMaxZ = mxZ;
        tc.regionDirty = true;
    }
}

namespace
{
    // The same stable per-vertex hash the interactive Roughen brush uses: a value
    // in [-1, 1] that depends only on the grid coordinate, so repeated dabs pile
    // the SAME bumps up instead of shimmering into noise.
    float vhash(uint32_t xi, uint32_t zi)
    {
        uint32_t n = xi * 73856093u ^ zi * 19349663u;
        n = (n ^ 61u) ^ (n >> 16u); n += n << 3u;
        n ^= n >> 4u; n *= 0x27D4EB2Du; n ^= n >> 15u;
        return static_cast<float>(n & 0x00FFFFFFu)
             / static_cast<float>(0x01000000u) * 2.0f - 1.0f;
    }

    // Beyond any landscape; keeps the index arithmetic of excavatePolygon finite.
    constexpr float kMaxCoord = 1.0e7f;

    // Squared distance from (px, pz) to the segment a–b.
    float segmentDist2(float px, float pz, const glm::vec2& a, const glm::vec2& b)
    {
        const float abx = b.x - a.x, abz = b.y - a.y;
        const float len2 = abx * abx + abz * abz;
        float t = 0.0f;
        if (len2 > 0.0f)
            t = std::clamp(((px - a.x) * abx + (pz - a.y) * abz) / len2, 0.0f, 1.0f);
        const float dx = px - (a.x + t * abx), dz = pz - (a.y + t * abz);
        return dx * dx + dz * dz;
    }

    // What excavatePolygon checks before it touches anything, and the vertex rect
    // it walks: shared with excavateReach, so a caller that snapshots "what the
    // dig may move" snapshots exactly the rect the dig reads (WaterLake.cpp).
    struct Reach
    {
        bool  valid = false;      // arguments usable (excavatePolygon's ok)
        bool  any   = false;      // and the polygon with its bank reaches the terrain
        glm::vec2 lo{ 0.0f }, hi{ 0.0f };
        float reach = 0.0f;
        int   x0 = 0, z0 = 0, x1 = -1, z1 = -1;
    };

    Reach reachOf(const TerrainComponent& tc, const std::vector<glm::vec2>& polygon,
                  const ExcavateParams& params)
    {
        Reach out;
        if (tc.sizeX <= 0.0f || tc.sizeZ <= 0.0f) return out;
        if (polygon.size() < 3 || !std::isfinite(params.amount) || !std::isfinite(params.falloff) ||
            !std::isfinite(params.bankIn) || !std::isfinite(params.edgeHeight)) return out;

        glm::vec2 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
        double area2 = 0.0;
        for (size_t i = 0; i < polygon.size(); ++i)
        {
            const glm::vec2& p = polygon[i];
            const glm::vec2& q = polygon[(i + 1) % polygon.size()];
            if (!std::isfinite(p.x) || !std::isfinite(p.y) ||
                std::fabs(p.x) > kMaxCoord || std::fabs(p.y) > kMaxCoord) return out;
            lo = glm::min(lo, p); hi = glm::max(hi, p);
            area2 += static_cast<double>(p.x) * q.y - static_cast<double>(q.x) * p.y;
        }
        if (std::fabs(area2) <= 1e-12) return out;   // a line or a point: nothing to dig
        out.lo = lo; out.hi = hi;
        out.valid = true;

        // The rect needs a grid; before ensureHeights there may be none yet.
        const uint32_t res = tc.resolution;
        if (res < 2) return out;
        const float halfX = tc.sizeX * 0.5f, halfZ = tc.sizeZ * 0.5f;
        const float stepX = tc.sizeX / static_cast<float>(res - 1);
        const float stepZ = tc.sizeZ / static_cast<float>(res - 1);

        // A vertex this close to the outline is on it: weight 1, whatever rounding
        // says about a slanted edge. A fraction of a grid cell, far below anything a
        // caller means by "outside".
        const float onEdge = 1e-4f * std::min(stepX, stepZ);
        out.reach = std::max({ std::max(0.0f, params.falloff), std::max(0.0f, params.bankIn), onEdge });

        // A polygon wholly off the terrain (bank included) is a legal request that
        // moves nothing.
        if (hi.x + out.reach < -halfX || lo.x - out.reach > halfX ||
            hi.y + out.reach < -halfZ || lo.y - out.reach > halfZ)
            return out;

        auto gridIndex = [res](float q, bool up)
        {
            return static_cast<int>(std::clamp(up ? std::ceil(q) : std::floor(q),
                                               0.0f, static_cast<float>(res - 1)));
        };
        out.x0 = gridIndex((lo.x - out.reach + halfX) / stepX, false);
        out.x1 = gridIndex((hi.x + out.reach + halfX) / stepX, true);
        out.z0 = gridIndex((lo.y - out.reach + halfZ) / stepZ, false);
        out.z1 = gridIndex((hi.y + out.reach + halfZ) / stepZ, true);
        out.any = true;
        return out;
    }
}

bool excavateReach(const TerrainComponent& tc, const std::vector<glm::vec2>& polygon,
                   const ExcavateParams& params, int& x0, int& z0, int& x1, int& z1)
{
    const Reach r = reachOf(tc, polygon, params);
    if (!r.any) return false;
    x0 = r.x0; z0 = r.z0; x1 = r.x1; z1 = r.z1;
    return true;
}

const char* opName(Op op)
{
    switch (op)
    {
    case Op::Raise:   return "raise";
    case Op::Lower:   return "lower";
    case Op::Set:     return "set";
    case Op::Flatten: return "flatten";
    case Op::Smooth:  return "smooth";
    case Op::Roughen: return "roughen";
    }
    return "raise";
}

bool opFromName(const char* name, Op& out)
{
    if (!name) return false;
    const std::string s(name);
    if (s == "raise")   { out = Op::Raise;   return true; }
    if (s == "lower")   { out = Op::Lower;   return true; }
    if (s == "set")     { out = Op::Set;     return true; }
    if (s == "flatten") { out = Op::Flatten; return true; }
    if (s == "smooth")  { out = Op::Smooth;  return true; }
    if (s == "roughen") { out = Op::Roughen; return true; }
    return false;
}

void ensureHeights(TerrainComponent& tc)
{
    // ── The 2ⁿ+1 snap, taken here instead of at the next regen ───────────────
    // TerrainSystem does this on its next pass anyway (so chunk LOD0 vertices land
    // exactly on source grid points). Doing it BEFORE the brush is what keeps a
    // caller's arithmetic honest: at resolution 128 the grid step is size/127,
    // and one regen later it is size/128 with every height resampled.
    // A field that exists at its resolution is taken as it is: a region of fine tiles (LandscapeTileTerrain.h) is up to 4097 a
    // side and only ever lives on the stack. The cap is for a landscape entity, whose meshes and body stop at 1025.
    const bool whole = tc.resolution >= 2 && tc.sculptHeights.size() == static_cast<size_t>(tc.resolution) * tc.resolution;
    const uint32_t r0 = whole ? tc.resolution : std::clamp(tc.resolution, 2u, kTerrainMaxResolution);
    uint32_t cells = r0 - 1, p = 1;
    while (p < cells) p <<= 1;
    const uint32_t snapped = p + 1;
    if (snapped != r0)
    {
        if (tc.sculptHeights.size() == static_cast<size_t>(r0) * r0)
            tc.sculptHeights = resampleHeightField(tc.sculptHeights, r0, snapped);
        tc.resolution = snapped;
        tc.dirty      = true;   // the chunk grid itself changes, so a full rebuild
    }
    else
        tc.resolution = r0;

    const size_t want = static_cast<size_t>(tc.resolution) * tc.resolution;
    if (tc.sculptHeights.size() == want) return;
    tc.sculptHeights = computeTerrainHeightField(tc);
}

Result ramp(TerrainComponent& tc, float ax, float az, float heightA, float bx, float bz, float heightB,
            float radius, float falloff, float blend)
{
    Result r;
    if (tc.sizeX <= 0.0f || tc.sizeZ <= 0.0f) return r;
    radius  = std::max(0.0f, radius);
    falloff = std::max(0.0f, falloff);
    const float outer = radius + falloff;
    const float abx = bx - ax, abz = bz - az, len2 = abx * abx + abz * abz;
    if (outer <= 0.0f || len2 < 1e-6f) return r;

    ensureHeights(tc);
    const uint32_t res = tc.resolution;
    if (tc.sculptHeights.size() != static_cast<size_t>(res) * res) return r;
    const float halfX = tc.sizeX * 0.5f, halfZ = tc.sizeZ * 0.5f;
    const float stepX = tc.sizeX / static_cast<float>(res - 1), stepZ = tc.sizeZ / static_cast<float>(res - 1);
    const float mnX = std::min(ax, bx) - outer, mxX = std::max(ax, bx) + outer;
    const float mnZ = std::min(az, bz) - outer, mxZ = std::max(az, bz) + outer;
    const int x0 = std::max(0, static_cast<int>(std::floor((mnX + halfX) / stepX)));
    const int x1 = std::min<int>(static_cast<int>(res) - 1, static_cast<int>(std::ceil((mxX + halfX) / stepX)));
    const int z0 = std::max(0, static_cast<int>(std::floor((mnZ + halfZ) / stepZ)));
    const int z1 = std::min<int>(static_cast<int>(res) - 1, static_cast<int>(std::ceil((mxZ + halfZ) / stepZ)));
    r.ok = true;
    blend = std::clamp(blend, 0.0f, 1.0f);
    bool first = true;
    for (int zi = z0; zi <= z1; ++zi)
        for (int xi = x0; xi <= x1; ++xi)
        {
            const float px = -halfX + static_cast<float>(xi) * stepX, pz = -halfZ + static_cast<float>(zi) * stepZ;
            const float t = std::clamp(((px - ax) * abx + (pz - az) * abz) / len2, 0.0f, 1.0f);
            const float dx = px - (ax + t * abx), dz = pz - (az + t * abz);
            const float dist = std::sqrt(dx * dx + dz * dz);   // to the segment
            if (dist >= outer) continue;
            const float w = dist <= radius ? 1.0f : 1.0f - (dist - radius) / falloff;
            float& h = tc.sculptHeights[static_cast<size_t>(zi) * res + static_cast<size_t>(xi)];
            const float before = h;
            h += w * blend * (heightA + (heightB - heightA) * t - h);
            if (h != before) ++r.changed;
            r.minHeight = first ? h : std::min(r.minHeight, h);
            r.maxHeight = first ? h : std::max(r.maxHeight, h);
            first = false;
        }
    if (r.changed > 0) markRegionDirty(tc, mnX, mnZ, mxX, mxZ);
    r.centerHeight = terrainHeightAt(tc, bx, bz);
    return r;
}

Result apply(TerrainComponent& tc, float localX, float localZ, Op op,
             float radius, float falloff, float amount)
{
    Result r;
    if (tc.sizeX <= 0.0f || tc.sizeZ <= 0.0f) return r;

    radius  = std::max(0.0f, radius);
    falloff = std::max(0.0f, falloff);
    const float outer = radius + falloff;
    if (outer <= 0.0f) return r;

    ensureHeights(tc);
    const uint32_t res = tc.resolution;
    if (tc.sculptHeights.size() != static_cast<size_t>(res) * res) return r;

    const float halfX = tc.sizeX * 0.5f;
    const float halfZ = tc.sizeZ * 0.5f;
    const float stepX = tc.sizeX / static_cast<float>(res - 1);
    const float stepZ = tc.sizeZ / static_cast<float>(res - 1);

    // The brush centre's own height, sampled BEFORE anything moves — Flatten's
    // target, and the "what is under the cursor" the caller gets back.
    const float centerBefore = terrainHeightAt(tc, localX, localZ);

    // Vertex rect around the dab. Everything outside it has weight 0 by
    // construction, so the loop never walks the whole grid for a small brush.
    auto toGrid = [](float v, float lo, float step) { return (v - lo) / step; };
    const int x0 = std::max(0, static_cast<int>(std::floor(toGrid(localX - outer, -halfX, stepX))));
    const int x1 = std::min<int>(static_cast<int>(res) - 1,
                                 static_cast<int>(std::ceil(toGrid(localX + outer, -halfX, stepX))));
    const int z0 = std::max(0, static_cast<int>(std::floor(toGrid(localZ - outer, -halfZ, stepZ))));
    const int z1 = std::min<int>(static_cast<int>(res) - 1,
                                 static_cast<int>(std::ceil(toGrid(localZ + outer, -halfZ, stepZ))));

    r.ok = true;   // legal request; a dab entirely off the terrain simply changes nothing
    if (x0 > x1 || z0 > z1)
    {
        r.centerHeight = centerBefore;
        return r;
    }

    auto weightAt = [&](float dist) -> float
    {
        if (dist >= outer) return 0.0f;
        if (dist <= radius) return 1.0f;
        if (falloff < 0.001f) return 0.0f;
        return 1.0f - (dist - radius) / falloff;
    };

    // Smooth reads its neighbourhood from the state before this dab, so the
    // result does not depend on which vertex the loop reached first.
    const std::vector<float> before = (op == Op::Smooth) ? tc.sculptHeights
                                                         : std::vector<float>{};

    float mn = std::numeric_limits<float>::max();
    float mx = std::numeric_limits<float>::lowest();

    for (int zi = z0; zi <= z1; ++zi)
    {
        const float wz = -halfZ + static_cast<float>(zi) * stepZ;
        for (int xi = x0; xi <= x1; ++xi)
        {
            const float wx = -halfX + static_cast<float>(xi) * stepX;
            const float dx = wx - localX, dz = wz - localZ;
            const float w  = weightAt(std::sqrt(dx * dx + dz * dz));
            if (w <= 0.0f) continue;

            float& h = tc.sculptHeights[static_cast<size_t>(zi) * res + xi];
            const float was = h;

            switch (op)
            {
            case Op::Raise:  h += w * amount; break;
            case Op::Lower:  h -= w * amount; break;
            // Set and Flatten blend by the WEIGHT alone: inside `radius` the
            // vertex lands exactly on the target, across the falloff it eases in.
            // That is what makes "set the height at this position" mean it in one
            // call, rather than converging over an unspecified number of them.
            case Op::Set:     h += w * (amount - h); break;
            case Op::Flatten: h += w * (centerBefore - h); break;
            case Op::Smooth:
            {
                float sum = 0.0f; int cnt = 0;
                for (int dzi = -1; dzi <= 1; ++dzi)
                    for (int dxi = -1; dxi <= 1; ++dxi)
                    {
                        const int nz = zi + dzi, nx = xi + dxi;
                        if (nz < 0 || nx < 0 ||
                            nz >= static_cast<int>(res) || nx >= static_cast<int>(res)) continue;
                        sum += before[static_cast<size_t>(nz) * res + nx];
                        ++cnt;
                    }
                const float avg   = cnt > 0 ? sum / static_cast<float>(cnt) : h;
                const float blend = std::clamp(w * amount, 0.0f, 1.0f);
                h += blend * (avg - h);
                break;
            }
            case Op::Roughen:
                h += vhash(static_cast<uint32_t>(xi), static_cast<uint32_t>(zi)) * w * amount;
                break;
            }

            if (h != was) ++r.changed;
            mn = std::min(mn, h);
            mx = std::max(mx, h);
        }
    }

    if (r.changed > 0)
        markRegionDirty(tc, localX - outer, localZ - outer, localX + outer, localZ + outer);

    if (mn <= mx) { r.minHeight = mn; r.maxHeight = mx; }
    r.centerHeight = terrainHeightAt(tc, localX, localZ);
    return r;
}

Result lowerToFloor(TerrainComponent& tc, float localX, float localZ,
                    float radius, float falloff, float floorY, float blend, float wetLevel)
{
    Result r;
    if (tc.sizeX <= 0.0f || tc.sizeZ <= 0.0f) return r;
    if (!std::isfinite(localX) || !std::isfinite(localZ) || !std::isfinite(radius) ||
        !std::isfinite(falloff) || !std::isfinite(floorY) || !std::isfinite(blend)) return r;
    const bool capToWet = !std::isnan(wetLevel);          // NaN (the default): disabled
    if (capToWet && !std::isfinite(wetLevel)) return r;   // an infinity is bad input, not "disabled"

    radius  = std::max(0.0f, radius);
    falloff = std::max(0.0f, falloff);
    blend   = std::clamp(blend, 0.0f, 1.0f);
    const float outer = radius + falloff;
    if (outer <= 0.0f) return r;

    ensureHeights(tc);
    const uint32_t res = tc.resolution;
    if (tc.sculptHeights.size() != static_cast<size_t>(res) * res) return r;

    const float halfX = tc.sizeX * 0.5f;
    const float halfZ = tc.sizeZ * 0.5f;
    const float stepX = tc.sizeX / static_cast<float>(res - 1);
    const float stepZ = tc.sizeZ / static_cast<float>(res - 1);

    r.ok = true;
    r.centerHeight = terrainHeightAt(tc, localX, localZ);
    const int x0 = std::max(0, static_cast<int>(std::floor((localX - outer + halfX) / stepX)));
    const int x1 = std::min<int>(static_cast<int>(res) - 1,
                                 static_cast<int>(std::ceil((localX + outer + halfX) / stepX)));
    const int z0 = std::max(0, static_cast<int>(std::floor((localZ - outer + halfZ) / stepZ)));
    const int z1 = std::min<int>(static_cast<int>(res) - 1,
                                 static_cast<int>(std::ceil((localZ + outer + halfZ) / stepZ)));
    if (x0 > x1 || z0 > z1 || blend <= 0.0f) return r;

    float mn = std::numeric_limits<float>::max();
    float mx = std::numeric_limits<float>::lowest();
    int cx0 = std::numeric_limits<int>::max(), cx1 = -1, cz0 = std::numeric_limits<int>::max(), cz1 = -1;
    for (int zi = z0; zi <= z1; ++zi)
    {
        const float wz = -halfZ + static_cast<float>(zi) * stepZ;
        for (int xi = x0; xi <= x1; ++xi)
        {
            const float wx = -halfX + static_cast<float>(xi) * stepX;
            const float dx = wx - localX, dz = wz - localZ;
            const float dist = std::sqrt(dx * dx + dz * dz);
            float w = 0.0f;
            if (dist <= radius)         w = 1.0f;
            else if (dist < outer && falloff >= 0.001f) w = 1.0f - (dist - radius) / falloff;
            if (w <= 0.0f) continue;

            float& h = tc.sculptHeights[static_cast<size_t>(zi) * res + xi];
            const float was = h;
            const float f = std::clamp(w * blend, 0.0f, 1.0f);

            if (!capToWet)
            {
                // f == 1 assigns: h + 1 * (floor - h) is not bit-equal to floor, and
                // "the bed is at the floor" is what a caller checks.
                if (was > floorY && f > 0.0f)
                    h = (f >= 1.0f) ? floorY : was + f * (floorY - was);
            }
            else
            {
                // Ground above the water goes down to its level at once, not paced
                // (Thema 188): a vertex half way down is still above the sheet, the
                // shore clipping takes the water off it, and dug ground with no water
                // over it is exactly the crater this cap exists to prevent. Whether
                // the water reaches it at all is the caller's to check (the water
                // brush puts back every vertex its sheet does not cover).
                const float top = std::min(was, wetLevel);
                // How far the old, uncapped dig would have gone, from there.
                const float oldBlended = (top > floorY && f > 0.0f)
                                        ? ((f >= 1.0f) ? floorY : top + f * (floorY - top))
                                        : top;
                // The raw ceiling for THIS dab: below half weight, the circle's own
                // paint (the identical weight, WaterField::addCircle) would not have
                // turned this ground wet from a single dab, so the target is the
                // water's level, not the floor — nothing ever sinks below the water
                // the dab did not wet. From half weight to full it eases linearly to
                // the floor, same shape as the weight itself. NOT blended further
                // (unlike `oldBlended`): on uphill ground this is what lets the edge
                // of the stroke's own wet reach land exactly on the level in one dab,
                // instead of only halfway there and still above it (which would clip
                // the water at the lattice corner it was just painted onto — "water
                // stops too early" on a slope, the OTHER half of what a blend-only
                // cap gets wrong).
                const float capTarget = (w >= 1.0f) ? floorY
                                       : (w < 0.5f)  ? wetLevel
                                                     : wetLevel + (w - 0.5f) / 0.5f * (floorY - wetLevel);
                // Whichever digs less wins (max: digging lowers) — never past where
                // this dab's own paint already wets it — then never past the
                // level-capped height (min: an excavation never raises).
                h = std::min(top, std::max(oldBlended, capTarget));
            }
            if (h != was)
            {
                ++r.changed;
                cx0 = std::min(cx0, xi); cx1 = std::max(cx1, xi);
                cz0 = std::min(cz0, zi); cz1 = std::max(cz1, zi);
            }
            mn = std::min(mn, h);
            mx = std::max(mx, h);
        }
    }

    if (r.changed > 0)
        markRegionDirty(tc,
                        -halfX + static_cast<float>(cx0) * stepX - stepX,
                        -halfZ + static_cast<float>(cz0) * stepZ - stepZ,
                        -halfX + static_cast<float>(cx1) * stepX + stepX,
                        -halfZ + static_cast<float>(cz1) * stepZ + stepZ);
    if (mn <= mx) { r.minHeight = mn; r.maxHeight = mx; }
    r.centerHeight = terrainHeightAt(tc, localX, localZ);
    return r;
}

Result excavatePolygon(TerrainComponent& tc, const std::vector<glm::vec2>& polygon,
                       const ExcavateParams& params)
{
    Result r;
    // Arguments first, before ensureHeights: a refused call bakes nothing.
    if (!reachOf(tc, polygon, params).valid) return r;

    const float falloff = std::max(0.0f, params.falloff);
    const float bankIn  = std::max(0.0f, params.bankIn);
    const float depth   = std::max(0.0f, params.amount);

    ensureHeights(tc);
    const uint32_t res = tc.resolution;
    if (tc.sculptHeights.size() != static_cast<size_t>(res) * res) return r;

    // Again, on the grid ensureHeights may just have snapped to 2ⁿ+1.
    const Reach rr = reachOf(tc, polygon, params);
    if (!rr.valid) return r;
    const glm::vec2 lo = rr.lo, hi = rr.hi;
    const float reach = rr.reach;

    const float halfX = tc.sizeX * 0.5f, halfZ = tc.sizeZ * 0.5f;
    const float stepX = tc.sizeX / static_cast<float>(res - 1);
    const float stepZ = tc.sizeZ / static_cast<float>(res - 1);
    const float onEdge  = 1e-4f * std::min(stepX, stepZ);   // as reachOf: on the outline

    r.ok = true;   // legal request; a polygon entirely off the terrain simply changes nothing

    const float centerX = 0.5f * (lo.x + hi.x), centerZ = 0.5f * (lo.y + hi.y);
    r.centerHeight = terrainHeightAt(tc, centerX, centerZ);
    if (!rr.any) return r;   // wholly off the terrain, bank included

    // Grid index of a terrain-local coordinate, rounded down or up and clamped to
    // the grid in float first: a huge bank must not overflow the cast.
    auto gridIndex = [res](float q, bool up)
    {
        return static_cast<int>(std::clamp(up ? std::ceil(q) : std::floor(q),
                                           0.0f, static_cast<float>(res - 1)));
    };

    // Vertex rect the polygon and its bank can reach (reachOf). Everything outside
    // it has weight 0, so a small lake on a big landscape never walks the whole grid.
    const int x0 = rr.x0, x1 = rr.x1, z0 = rr.z0, z1 = rr.z1;

    const int W = x1 - x0 + 1, H = z1 - z0 + 1;
    const size_t cells = static_cast<size_t>(W) * H;
    auto at = [W, x0, z0](int xi, int zi) { return static_cast<size_t>(zi - z0) * W + (xi - x0); };

    // ── Which vertices are inside: even-odd, one scanline per grid row ──────
    // Edges are half-open in z (a.z <= z < b.z), so a scanline through a polygon
    // vertex counts it once.
    std::vector<uint8_t> inside(cells, 0);
    {
        std::vector<float> xs;
        for (int zi = z0; zi <= z1; ++zi)
        {
            const float wz = -halfZ + static_cast<float>(zi) * stepZ;
            xs.clear();
            for (size_t i = 0; i < polygon.size(); ++i)
            {
                const glm::vec2& a = polygon[i];
                const glm::vec2& b = polygon[(i + 1) % polygon.size()];
                if ((a.y <= wz) == (b.y <= wz)) continue;
                xs.push_back(a.x + (wz - a.y) / (b.y - a.y) * (b.x - a.x));
            }
            std::sort(xs.begin(), xs.end());
            for (size_t k = 0; k + 1 < xs.size(); k += 2)
            {
                // A span wholly beyond the rect is skipped BEFORE the clamp: clamped,
                // one past the border would land on the border column and mark a
                // vertex that is outside the polygon as inside it.
                const float qa = (xs[k] + halfX) / stepX, qb = (xs[k + 1] + halfX) / stepX;
                if (qb < static_cast<float>(x0) || qa > static_cast<float>(x1)) continue;
                const int xa = std::max(x0, gridIndex(qa, true));
                const int xb = std::min(x1, gridIndex(qb, false));
                for (int xi = xa; xi <= xb; ++xi) inside[at(xi, zi)] = 1;
            }
        }
    }

    // ── Distance of the rest to the outline, only where a bank reaches ──────
    // Edge by edge, over the vertices within `reach` of that edge's box: a long
    // outline costs its length times the bank width, not the polygon's area.
    // Inside vertices are skipped too, UNLESS `bankIn` needs their distance.
    constexpr float kFar = std::numeric_limits<float>::max();
    std::vector<float> dist2(cells, kFar);
    for (size_t i = 0; i < polygon.size(); ++i)
    {
        const glm::vec2& a = polygon[i];
        const glm::vec2& b = polygon[(i + 1) % polygon.size()];
        const int ex0 = std::max(x0, gridIndex((std::min(a.x, b.x) - reach + halfX) / stepX, false));
        const int ex1 = std::min(x1, gridIndex((std::max(a.x, b.x) + reach + halfX) / stepX, true));
        const int ez0 = std::max(z0, gridIndex((std::min(a.y, b.y) - reach + halfZ) / stepZ, false));
        const int ez1 = std::min(z1, gridIndex((std::max(a.y, b.y) + reach + halfZ) / stepZ, true));
        for (int zi = ez0; zi <= ez1; ++zi)
        {
            const float wz = -halfZ + static_cast<float>(zi) * stepZ;
            for (int xi = ex0; xi <= ex1; ++xi)
            {
                const size_t c = at(xi, zi);
                if (inside[c] && bankIn <= 0.0f) continue;
                const float wx = -halfX + static_cast<float>(xi) * stepX;
                dist2[c] = std::min(dist2[c], segmentDist2(wx, wz, a, b));
            }
        }
    }

    // 0 outside the bank, 1 on the outline and inward of it, smoothstep across
    // `falloff` between — the OUTWARD bank, same as ever, `bankIn` does not
    // touch it. Only called for vertices outside the polygon.
    auto outWeight = [&](size_t c) -> float
    {
        const float d2 = dist2[c];
        if (d2 >= kFar) return 0.0f;
        const float d = std::sqrt(d2);
        if (d <= onEdge) return 1.0f;
        if (d >= falloff) return 0.0f;
        const float t = 1.0f - d / falloff;
        return t * t * (3.0f - 2.0f * t);
    };

    // Floor mode, `bankIn` > 0: the clamp ceiling for a vertex `d` metres inside
    // the outline. `edgeHeight` right on it, `amount` from `bankIn` in and
    // beyond — see ExcavateParams::bankIn.
    auto insideTarget = [&](float d) -> float
    {
        if (d >= bankIn) return params.amount;
        const float t = d / bankIn;
        const float s = t * t * (3.0f - 2.0f * t);
        return params.edgeHeight + s * (params.amount - params.edgeHeight);
    };

    float mn = std::numeric_limits<float>::max();
    float mx = std::numeric_limits<float>::lowest();
    int cx0 = x1, cx1 = x0, cz0 = z1, cz1 = z0;   // vertices that actually moved

    for (int zi = z0; zi <= z1; ++zi)
        for (int xi = x0; xi <= x1; ++xi)
        {
            const size_t c = at(xi, zi);
            float& h = tc.sculptHeights[static_cast<size_t>(zi) * res + xi];
            const float was = h;
            float newH = was;

            if (inside[c])
            {
                if (bankIn <= 0.0f)
                {
                    // w == 1 assigns, it does not blend: h + 1 * (floor - h) is not
                    // bit-equal to floor, and "the bottom is at the floor" is the
                    // thing a caller checks.
                    if (params.mode == ExcavateMode::Floor) { if (was > params.amount) newH = params.amount; }
                    else                                      newH = was - depth;
                }
                else
                {
                    const float d2 = dist2[c];
                    const float d  = (d2 >= kFar) ? bankIn : std::sqrt(d2);
                    if (params.mode == ExcavateMode::Floor)
                    {
                        const float target = insideTarget(d);
                        if (was > target) newH = target;
                    }
                    else
                    {
                        const float t = (d >= bankIn) ? 1.0f : d / bankIn;
                        const float s = t * t * (3.0f - 2.0f * t);
                        newH = was - s * depth;
                    }
                }
            }
            else
            {
                const float w = outWeight(c);
                if (w <= 0.0f) continue;
                if (params.mode == ExcavateMode::Floor)
                {
                    // `bankIn` > 0: this is the water-aware mode (ExcavateParams::
                    // bankIn), and the outward bank has to agree with the inward one
                    // AT the outline (both reach exactly `edgeHeight` there) or the
                    // two meet as a cliff — ground just inside pulled down to
                    // `edgeHeight`, ground just outside still at its old height,
                    // whatever that was (Thema 174 Schritt 13, second pass: the
                    // first pass set `falloff` to 0 instead, which silently was that
                    // cliff on any ground that was not already flat at the outline).
                    // Outward of the outline the ground only ever eases DOWN toward
                    // `edgeHeight` where it stood above it — never below the water's
                    // own level, so the dry-moat bug this schritt fixes cannot come
                    // back — and back up to its own old height by `falloff` metres
                    // out, same shape as ever.
                    const float outTarget = (bankIn > 0.0f) ? params.edgeHeight : params.amount;
                    if (was > outTarget)
                        newH = (w >= 1.0f) ? outTarget : was + w * (outTarget - was);
                }
                else
                    newH = (w >= 1.0f) ? was - depth : was - w * depth;
            }

            h = newH;
            if (h != was)
            {
                ++r.changed;
                cx0 = std::min(cx0, xi); cx1 = std::max(cx1, xi);
                cz0 = std::min(cz0, zi); cz1 = std::max(cz1, zi);
            }
            mn = std::min(mn, h);
            mx = std::max(mx, h);
        }

    if (r.changed > 0)
    {
        // The vertices that moved, one grid step wider: a vertex on a chunk border
        // belongs to both chunks, and the dirty test is on the chunk rectangles.
        markRegionDirty(tc,
                        -halfX + static_cast<float>(cx0) * stepX - stepX,
                        -halfZ + static_cast<float>(cz0) * stepZ - stepZ,
                        -halfX + static_cast<float>(cx1) * stepX + stepX,
                        -halfZ + static_cast<float>(cz1) * stepZ + stepZ);
    }

    if (mn <= mx) { r.minHeight = mn; r.maxHeight = mx; }
    r.centerHeight = terrainHeightAt(tc, centerX, centerZ);
    return r;
}

} // namespace TerrainSculpt
