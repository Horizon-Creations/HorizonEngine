#include "HorizonScene/WaterQuery.h"
#include "HorizonScene/WaterMesh.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/TransformHierarchy.h"
#include "HorizonScene/TerrainMeshGenerator.h"
#include "HorizonScene/Components/TerrainComponent.h"
#include "HorizonScene/Components/EnvironmentComponent.h"
#include "HorizonScene/Components/LandscapeWorldComponent.h"
#include "HorizonScene/LandscapeRuntime.h"   // a tile world's water region
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace HE::water
{

namespace
{
    // The most the physics waves lift the surface above its level, metres.
    float maxWaveHeight(const WaveTrain* trains)
    {
        float h = 0.0f;
        for (int i = 0; i < kPhysicsWaveCount; ++i) h += std::abs(waveAmplitude(trains[i]));
        return h;
    }

    bool finiteMat(const glm::mat4& m)
    {
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                if (!std::isfinite(m[c][r])) return false;
        return true;
    }
}

WaterIndex WaterIndex::build(HorizonWorld& world)
{
    WaterIndex index;
    index.refresh(world);
    return index;
}

void WaterIndex::refresh(HorizonWorld& world)
{
    auto& reg = world.registry();
    // The wind the sea follows (water::windTrain): the Environment's, if the scene has one.
    for (int i = 0; i < kPhysicsWaveCount; ++i) m_waves[i] = kPhysicsWaves[i];
    for (auto [ee, env] : reg.view<EnvironmentComponent>().each())
    {
        for (int i = 0; i < kPhysicsWaveCount; ++i)
            m_waves[i] = windTrain(kPhysicsWaves[i], env.windDirection, env.windSpeed);
        break;
    }
    std::vector<Entry> next;
    // One landscape's field into the snapshot; `e` comes with its entity, field and place.
    const auto add = [&](Entry e)
    {
        const Field& f = e.tc->water;
        // A field with bodies but no grid has no water to speak of; nothing to ask.
        if (f.bodies.empty() || !f.allocated()) return;
        const entt::entity entity = e.entity;
        if (!finiteMat(e.localToWorld)) return;
        // x/z of the local space must be reachable from the world's x/z alone: the
        // 2×2 block of the map that takes local (x, z) to world (x, z) has to invert.
        const float det = e.localToWorld[0][0] * e.localToWorld[2][2] - e.localToWorld[2][0] * e.localToWorld[0][2];
        if (!(std::abs(det) > 1.0e-12f)) return;
        e.worldToLocal = glm::inverse(e.localToWorld);

        // The turn of the landscape without its scale, for carrying the current into
        // world space (a current is a velocity: scaling the landscape must not speed it).
        for (int c = 0; c < 3; ++c)
        {
            const glm::vec3 col(e.localToWorld[c]);
            const float len = glm::length(col);
            e.rotation[c] = len > 1.0e-12f ? col / len : glm::vec3(c == 0, c == 1, c == 2);
        }

        // The cache of the wet rectangle survives a refresh as long as its key does.
        for (const Entry& old : m_entries)
            if (old.entity == entity)
            {
                e.boundsValid = old.boundsValid;  e.anyWet = old.anyWet;
                e.minX = old.minX;  e.minZ = old.minZ;  e.maxX = old.maxX;  e.maxZ = old.maxZ;
                e.minLevel = old.minLevel;  e.maxLevel = old.maxLevel;
                e.keyRevision = old.keyRevision;  e.keyRes = old.keyRes;
                e.keyGrid = old.keyGrid;  e.keyBodies = old.keyBodies;
                break;
            }
        next.push_back(std::move(e));
    };
    for (auto [entity, tc] : reg.view<TerrainComponent>().each())
    {
        Entry e;
        e.entity       = entity;
        e.tc           = &tc;
        e.localToWorld = HE::worldMatrixOf(world, entity);
        add(std::move(e));
    }
    // A tile world has no TerrainComponent; its water is the region the runtime keeps loaded
    // around the camera (LandscapeWater.h), a terrain of its own with heights in absolute
    // metres. It joins as one more landscape under the tile world's entity, so buoyancy, the
    // script queries and the underwater camera see a tile lake like any other. The region is
    // replaced as a whole when it changes: the entry holds it for as long as it is asked.
    if (const HE::LandscapeRuntime* rt = world.landscapeRuntime(); rt && rt->active())
        if (const auto region = rt->waterRegion(); region && region->terrain)
            for (const entt::entity entity : reg.view<LandscapeWorldComponent>())
            {
                Entry e;
                e.entity       = entity;
                e.keep         = region->terrain;
                e.tc           = e.keep.get();
                e.localToWorld = glm::translate(glm::mat4(1.0f), glm::vec3(region->centre - world.origin()));
                add(std::move(e));
                break;   // one runtime, one tile world
            }
    std::sort(next.begin(), next.end(),
              [](const Entry& a, const Entry& b) { return static_cast<uint32_t>(a.entity) < static_cast<uint32_t>(b.entity); });
    m_entries = std::move(next);
}

void WaterIndex::ensureBounds(Entry& e)
{
    const Field& f = e.tc->water;
    if (e.boundsValid && e.keyRevision == f.revision && e.keyRes == f.res &&
        e.keyGrid == static_cast<const void*>(f.coverage.data()) && e.keyBodies == f.bodies.size())
        return;

    const int res = static_cast<int>(f.res);
    int x0 = res, z0 = res, x1 = -1, z1 = -1;
    std::vector<uint8_t> used(65536, 0);
    // A stream's surface is the ground lifted, so its range is the range of the ground under its cells.
    std::vector<uint8_t> isStream(65536, 0);
    for (const Body& b : f.bodies) if (b.stream) isStream[b.id] = 1;
    float streamLo = std::numeric_limits<float>::max(), streamHi = std::numeric_limits<float>::lowest();
    bool anyStream = false;
    for (int z = 0; z < res; ++z)
        for (int x = 0; x < res; ++x)
        {
            const size_t i = static_cast<size_t>(z) * res + x;
            if (f.coverage[i] < kWet) continue;
            used[f.owner[i]] = 1;
            if (isStream[f.owner[i]])
            {
                const TerrainComponent& t = *e.tc;
                const float cx = -t.sizeX * 0.5f + (static_cast<float>(x) + 0.5f) * (t.sizeX / static_cast<float>(res));
                const float cz = -t.sizeZ * 0.5f + (static_cast<float>(z) + 0.5f) * (t.sizeZ / static_cast<float>(res));
                const float gh = terrainHeightAt(t, cx, cz);
                const Body* sb = f.findBody(f.owner[i]);
                if (std::isfinite(gh) && sb)
                {
                    streamLo = std::min(streamLo, gh);
                    streamHi = std::max(streamHi, streamSurfaceAt(t, *sb, cx, cz));
                    anyStream = true;
                }
            }
            x0 = std::min(x0, x); x1 = std::max(x1, x);
            z0 = std::min(z0, z); z1 = std::max(z1, z);
        }

    e.anyWet = x1 >= x0 && z1 >= z0;
    if (e.anyWet)
    {
        const TerrainComponent& tc = *e.tc;
        const float cw = tc.sizeX / static_cast<float>(res);
        const float ch = tc.sizeZ / static_cast<float>(res);
        e.minX = -tc.sizeX * 0.5f + static_cast<float>(x0) * cw;
        e.maxX = -tc.sizeX * 0.5f + static_cast<float>(x1 + 1) * cw;
        e.minZ = -tc.sizeZ * 0.5f + static_cast<float>(z0) * ch;
        e.maxZ = -tc.sizeZ * 0.5f + static_cast<float>(z1 + 1) * ch;
        bool first = true;
        for (const Body& b : f.bodies)
        {
            if (!used[b.id]) continue;
            float lo = b.level, hi = b.level;
            if (b.stream && anyStream) { lo = streamLo; hi = streamHi + kStreamLift; }
            e.minLevel = first ? lo : std::min(e.minLevel, lo);
            e.maxLevel = first ? hi : std::max(e.maxLevel, hi);
            first = false;
        }
    }
    e.boundsValid = true;
    e.keyRevision = f.revision;
    e.keyRes      = f.res;
    e.keyGrid     = f.coverage.data();
    e.keyBodies   = f.bodies.size();
}

void WaterIndex::regions(std::vector<Region>& out)
{
    out.clear();
    const float lift = maxWaveHeight(m_waves) + 1.0f;
    for (Entry& e : m_entries)
    {
        ensureBounds(e);
        if (!e.anyWet) continue;
        glm::vec3 lo(std::numeric_limits<float>::max());
        glm::vec3 hi(std::numeric_limits<float>::lowest());
        const float ys[2] = { e.minLevel - kRegionDepth, e.maxLevel };
        const float xs[2] = { e.minX, e.maxX };
        const float zs[2] = { e.minZ, e.maxZ };
        for (float lx : xs)
            for (float lz : zs)
                for (float ly : ys)
                {
                    const glm::vec3 p(e.localToWorld * glm::vec4(lx, ly, lz, 1.0f));
                    lo = glm::min(lo, p);
                    hi = glm::max(hi, p);
                }
        hi.y += lift;
        Region r;
        r.terrain = e.entity;
        r.min = lo;
        r.max = hi;
        out.push_back(r);
    }
}

uint64_t WaterIndex::revisionOf(entt::entity terrain) const
{
    for (const Entry& e : m_entries)
        if (e.entity == terrain) return e.tc->water.revision;
    return 0;
}

bool WaterIndex::entryAt(const Entry& e, float x, float z, double t, Surface& out) const
{
    const TerrainComponent& tc = *e.tc;
    // Local XZ from world XZ. The y of the probe is irrelevant for a landscape that is
    // not tilted, which is the only kind this supports.
    const glm::vec4 lp = e.worldToLocal * glm::vec4(x, 0.0f, z, 1.0f);
    const float lx = lp.x, lz = lp.z;
    const uint16_t id = bodyAt(tc, lx, lz);
    if (id == kNoBody) return false;
    const Body* body = tc.water.findBody(id);
    if (!body) return false;

    // The two things the sheet is clipped by (WaterMesh.h): the ground may not stand
    // above the level plus the overshoot. Where it does, no water is drawn, so none
    // carries a body either.
    const float ground = terrainHeightAt(tc, lx, lz);
    // A stream is the ground lifted by its depth (WaterMesh.h): there is no level to clip against.
    const bool stream = body->stream && std::isfinite(ground);
    if (!stream && tc.water.clipToGround && ground > body->level + tc.water.shoreOvershoot)
        return false;

    out.wet     = true;
    out.terrain = e.entity;
    out.body    = id;
    const float localLevel = stream ? streamSurfaceAt(tc, *body, lx, lz) : body->level;
    out.level   = (e.localToWorld * glm::vec4(lx, localLevel, lz, 1.0f)).y;
    // A film of a few decimetres carries no swell: the stream lies as calm as the mesh draws it.
    const WaveSample w = stream ? WaveSample{} : sampleWaves(m_waves, kPhysicsWaveCount, x, z, t);
    out.height  = out.level + w.height;
    out.normal  = glm::normalize(glm::vec3(-w.dhdx, 1.0f, -w.dhdz));
    const float groundY = (e.localToWorld * glm::vec4(lx, ground, lz, 1.0f)).y;
    out.depth   = std::max(0.0f, out.height - groundY);
    // A stream runs down the ground under the point; any other body has the one current of its physics.
    glm::vec2 lflow = body->physics.flow;
    if (stream)
    {
        const auto pool = streamPoolOf(tc, body->id);
        const float poolHere = pool ? streamPoolAt(*pool, tc, lx, lz) : 0.0f;
        lflow = poolHere > kStreamPoolStill ? glm::vec2(0.0f) : slopeToFlow(streamLineSlopeAt(tc, pool.get(), lx, lz));
    }
    out.flow    = e.rotation * glm::vec3(lflow.x, 0.0f, lflow.y);
    out.physics = body->physics;
    out.underwaterFog = body->underwaterFog;
    out.underwaterCaustics = body->underwaterCaustics;
    out.tessellation       = body->tessellation;
    return true;
}

bool WaterIndex::surfaceAt(float x, float z, double t, Surface& out) const
{
    out = Surface{};
    if (!std::isfinite(x) || !std::isfinite(z)) return false;
    bool found = false;
    Surface best;
    // m_entries is sorted by entity id, so on a tie the first (smaller id) stays.
    for (const Entry& e : m_entries)
    {
        Surface s;
        if (!entryAt(e, x, z, t, s)) continue;
        if (!found || s.height > best.height)
        {
            best  = s;
            found = true;
        }
    }
    if (found) out = best;
    return found;
}

float WaterIndex::heightAt(float x, float z, double t) const
{
    Surface s;
    return surfaceAt(x, z, t, s) ? s.height : std::numeric_limits<float>::quiet_NaN();
}

} // namespace HE::water
