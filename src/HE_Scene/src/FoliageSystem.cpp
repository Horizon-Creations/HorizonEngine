#include "HorizonScene/FoliageSystem.h"
#include "HorizonScene/FoliagePaint.h"
#include "HorizonScene/TerrainPaint.h"
#include "HorizonScene/Components/FoliageComponent.h"
#include "HorizonScene/Components/TerrainComponent.h"
#include "HorizonScene/TerrainMeshGenerator.h"
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace
{
    // Wang hash for deterministic per-instance pseudo-random values
    uint32_t wangHash(uint32_t n)
    {
        n = (n ^ 61u) ^ (n >> 16u);
        n += n << 3u;
        n ^= n >> 4u;
        n *= 0x27D4EB2Du;
        n ^= n >> 15u;
        return n;
    }

    float randFloat(uint32_t& state)
    {
        state = wangHash(state);
        return static_cast<float>(state & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    }

    // The bucket edge actually used: a layer asking for 0 (or less) gets the default,
    // and a terrain so large that the grid would run past kMaxBuckets gets a coarser
    // grid (a bucket is a culling unit, not a promise of its exact size).
    constexpr int64_t kMaxBuckets = 4'000'000;

    float usableBucketSize(float asked)
    {
        return asked >= 1.0f ? asked : 32.0f;
    }

    // ── Bucket sort ─────────────────────────────────────────────────────────
    // `local` is the scatter in generation order, terrain-local. Counting sort by
    // grid cell, stable, so inside a bucket the scatter's own order survives. O(N)
    // time, one transient array of cell ids; the result is the only copy kept.
    std::shared_ptr<const FoliageStore> sortIntoBuckets(const std::vector<glm::mat4>& local, const std::vector<glm::uvec4>& pose,
                                                        float sizeX, float sizeZ, float bucketSize)
    {
        auto store = std::make_shared<FoliageStore>();
        float edge = usableBucketSize(bucketSize);
        int nx = 1, nz = 1;
        for (;;)
        {
            nx = std::max(1, static_cast<int>(std::ceil(sizeX / edge)));
            nz = std::max(1, static_cast<int>(std::ceil(sizeZ / edge)));
            if (static_cast<int64_t>(nx) * nz <= kMaxBuckets) break;
            edge *= 2.0f;
        }
        store->bucketSize = bucketSize;   // what was ASKED, not the edge the grid ended up with
        store->edge       = edge;
        store->gridX      = nx;
        store->gridZ      = nz;

        const size_t n          = local.size();
        const size_t cellCount  = static_cast<size_t>(nx) * static_cast<size_t>(nz);
        const float  halfX      = sizeX * 0.5f;
        const float  halfZ      = sizeZ * 0.5f;
        const float  inv        = 1.0f / edge;

        std::vector<uint32_t> cellOf(n);
        std::vector<uint32_t> start(cellCount + 1, 0u);
        for (size_t i = 0; i < n; ++i)
        {
            const int ix = std::clamp(static_cast<int>((local[i][3].x + halfX) * inv), 0, nx - 1);
            const int iz = std::clamp(static_cast<int>((local[i][3].z + halfZ) * inv), 0, nz - 1);
            cellOf[i] = static_cast<uint32_t>(iz) * static_cast<uint32_t>(nx) + static_cast<uint32_t>(ix);
            ++start[cellOf[i] + 1];
        }
        for (size_t c = 0; c < cellCount; ++c) start[c + 1] += start[c];

        store->local.resize(n);
        store->pose.resize(n);
        std::vector<uint32_t> cursor(start.begin(), start.end() - 1);
        for (size_t i = 0; i < n; ++i)
        {
            const uint32_t to = cursor[cellOf[i]]++;
            store->local[to] = local[i];
            store->pose[to]  = pose[i];
        }

        for (size_t c = 0; c < cellCount; ++c)
        {
            if (start[c + 1] == start[c]) continue;
            FoliageBucket b;
            b.first = start[c];
            b.count = start[c + 1] - start[c];
            for (uint32_t k = b.first; k < b.first + b.count; ++k)
                b.localBounds.expand(glm::vec3(store->local[k][3]));
            store->buckets.push_back(b);
        }
        return store;
    }

    // Distance between the two height samples a slope is taken from: one terrain
    // cell, so the slope is that of the surface the mesh actually draws (and not of
    // the noise between two of its vertices).
    float terrainSlopeStep(const TerrainComponent& tc)
    {
        const uint32_t res = std::clamp(tc.resolution, 2u, kTerrainMaxResolution);
        return std::max(0.1f, std::max(tc.sizeX, tc.sizeZ) / static_cast<float>(res - 1));
    }

    // 1 - N.y of the ground at a terrain-local spot (central differences): 0 flat,
    // ~0.29 for 45 degrees, the landscape material's own steepness measure.
    float steepnessAt(const TerrainComponent& tc, float lx, float lz, float step)
    {
        // The two samples stay on the terrain (terrainHeightAt clamps outside it, which
        // would halve the slope along the rim): shorter baseline there, same division.
        const float hx = tc.sizeX * 0.5f, hz = tc.sizeZ * 0.5f;
        const float x0 = std::max(lx - step, -hx), x1 = std::min(lx + step, hx);
        const float z0 = std::max(lz - step, -hz), z1 = std::min(lz + step, hz);
        const float gx = x1 > x0 ? (terrainHeightAt(tc, x1, lz) - terrainHeightAt(tc, x0, lz)) / (x1 - x0) : 0.0f;
        const float gz = z1 > z0 ? (terrainHeightAt(tc, lx, z1) - terrainHeightAt(tc, lx, z0)) / (z1 - z0) : 0.0f;
        return 1.0f - 1.0f / std::sqrt(1.0f + gx * gx + gz * gz);
    }

    // The painted weight of paint layer `layer` (0..7) at a terrain-local spot,
    // 0..1, from the texel it falls in. An unpainted landscape is layer 0 fully:
    // the same default the shader falls back to.
    float layerWeightAt(const TerrainComponent& tc, int layer, float lx, float lz)
    {
        if (tc.layerWeights.empty()) return layer == 0 ? 1.0f : 0.0f;
        const uint32_t wr = tc.weightRes;
        if (wr == 0 || tc.sizeX <= 0.0f || tc.sizeZ <= 0.0f) return 0.0f;
        const auto texel = [wr](float v, float size) {
            return static_cast<uint32_t>(std::clamp(static_cast<int>((v / size + 0.5f) * static_cast<float>(wr)),
                                                    0, static_cast<int>(wr) - 1));
        };
        uint8_t w[kTerrainMaxLayers] = {};
        if (!TerrainPaint::texelWeights(tc, texel(lx, tc.sizeX), texel(lz, tc.sizeZ), w))
            return layer == 0 ? 1.0f : 0.0f;   // a short blob: as unpainted
        return static_cast<float>(w[layer]) / 255.0f;
    }

    // One layer's scatter: the layout every layer always had, from the layer's own
    // seed, density, scale range and mask. Writes cachedInstances and store.
    void scatterLayer(const glm::vec3& origin, FoliageLayer& layer, const TerrainComponent& terrain)
    {
        if (layer.meshAssetId == HE::UUID{}) return;

        const float sizeX  = terrain.sizeX;
        const float sizeZ  = terrain.sizeZ;
        const float area   = sizeX * sizeZ;
        const int   count  = static_cast<int>(area * layer.density);
        if (count <= 0) return;

        layer.cachedInstances.reserve(static_cast<size_t>(count));
        // The same instances, terrain-local, in generation order: the input of the
        // bucket sort below. Transient — only the sorted copy lives on in the store.
        std::vector<glm::mat4> local;
        local.reserve(static_cast<size_t>(count));
        std::vector<glm::uvec4> pose;
        pose.reserve(static_cast<size_t>(count));

        const float halfX = sizeX * 0.5f;
        const float halfZ = sizeZ * 0.5f;

        // A painted mask thins the scatter by rejection: every candidate is
        // drawn exactly as for a uniform layer, then kept with the probability
        // the mask gives at that spot — 0 where the brush erased (an exclusion
        // area never gets an instance), 1 where nothing was painted. The
        // acceptance roll comes from its own per-candidate hash, NOT from the
        // shared stream, so the survivors keep exactly the position, rotation
        // and scale they have in the uniform layout: painting removes and
        // thins, it never reshuffles what stays.
        const bool     masked   = !layer.densityMask.empty();
        const uint32_t keepSalt = static_cast<uint32_t>(layer.seed) * 0x9E3779B9u;
        // The placement rules (FoliageLayer::slopeMin ..): rejection too, after
        // the mask, with a hash of their own so the survivors keep their pose.
        const bool     sloped    = layer.slopeMin > 0.0f || layer.slopeMax < 1.0f;
        const bool     highRule  = layer.heightMin > -FoliageLayer::kNoHeightLimit
                                || layer.heightMax <  FoliageLayer::kNoHeightLimit;
        const bool     weighted  = layer.weightLayer >= 0 && layer.weightLayer < kTerrainMaxLayers;
        const bool     ruled     = sloped || highRule || weighted;
        const uint32_t weightSalt = keepSalt ^ 0x68E31DA4u;
        const float    slopeStep  = terrainSlopeStep(terrain);

        uint32_t rngState = static_cast<uint32_t>(layer.seed) ^ 0xABCD1234u;
        for (int i = 0; i < count; ++i)
        {
            const float lx = randFloat(rngState) * sizeX - halfX;
            const float lz = randFloat(rngState) * sizeZ - halfZ;
            const float rotY   = randFloat(rngState) * 6.2831853f; // [0, 2π]
            const float scale  = layer.minScale
                               + randFloat(rngState) * (layer.maxScale - layer.minScale);
            if (masked)
            {
                const float keep = FoliagePaint::sample(layer, terrain, lx, lz);
                uint32_t roll = wangHash(static_cast<uint32_t>(i) ^ keepSalt);
                const float u = randFloat(roll);   // [0, 1)
                // Strict at both ends: a mask of exactly 0 rejects every
                // candidate (u can be 0), a mask of 1 keeps every one (u < 1).
                if (keep <= 0.0f || u >= keep) continue;
            }
            const float ly = terrainHeightAt(terrain, lx, lz);
            if (ruled)
            {
                // Hard limits first: no roll, the same answer for the same ground.
                if (origin.y + ly < layer.heightMin || origin.y + ly > layer.heightMax) continue;
                if (sloped)
                {
                    const float s = steepnessAt(terrain, lx, lz, slopeStep);
                    if (s < layer.slopeMin || s > layer.slopeMax) continue;
                }
                if (weighted)
                {
                    // Own roll (own salt): a mask and a weight on one layer must not
                    // draw the same number, or the two would only ever overlap.
                    uint32_t roll = wangHash(static_cast<uint32_t>(i) ^ weightSalt);
                    const float u = randFloat(roll);
                    const float keep = layerWeightAt(terrain, layer.weightLayer, lx, lz);
                    if (keep <= 0.0f || u >= keep) continue;
                }
            }

            // The terrain-local pose, built exactly as the world one always was:
            // translate, rotate about Y, scale. Rotating and scaling never touch the
            // translation column, so the world matrix is this one with its position
            // moved by `origin` — bit for bit what `translate(origin + local)` gave.
            // Yaw and scale as the store keeps them (16 bytes per plant, FoliagePose): the matrix is built from the
            // quantized values, so the GPU path, which rebuilds it from the 16 bytes, draws the same plant.
            const uint32_t yawQ = FoliagePose::yawBits(rotY), scaleQ = FoliagePose::scaleBits(scale);
            glm::mat4 m = glm::translate(glm::mat4(1.f), glm::vec3(lx, ly, lz));
            m = glm::rotate(m, FoliagePose::yawOf(yawQ), glm::vec3(0.f, 1.f, 0.f));
            m = glm::scale(m, glm::vec3(FoliagePose::scaleOf(scaleQ)));
            local.push_back(m);
            pose.push_back({ glm::floatBitsToUint(lx), glm::floatBitsToUint(ly), glm::floatBitsToUint(lz), yawQ | (scaleQ << 16) });

            const glm::vec3 worldPos = origin + glm::vec3(lx, ly, lz);
            m[3] = glm::vec4(worldPos, 1.0f);
            layer.cachedInstances.push_back(m);
        }

        layer.store = sortIntoBuckets(local, pose, sizeX, sizeZ, layer.bucketSize);
    }
}

// The scatter of one layer over a terrain that is not an entity (a tile of the world-scale landscape builds a TerrainComponent on
// the stack for each tile it scatters). The layout is a contract: the same terrain, layer and origin give the same instances.
void FoliageSystem::scatterLayer(const TerrainComponent& terrain, const glm::vec3& origin, FoliageLayer& layer)
{
    layer.cachedInstances.clear();
    layer.store.reset();
    ::scatterLayer(origin, layer, terrain);
}
