#pragma once
#include <Math/Math.h>
#include <Math/AABB.h>
#include <glm/gtc/packing.hpp>
#include <cmath>
#include <cstdint>
#include <vector>

// ── The renderer's view of one foliage layer ────────────────────────────────
// FoliageSystem scatters a layer once (deterministic, global, exactly the
// layout it always produced) and then sorts the result into buckets: a regular
// grid over the terrain, `bucketSize` metres a side. RenderExtractor reads THIS
// instead of walking every instance every frame: it classifies the few hundred
// buckets against the camera and emits one cluster per visible bucket
// (FoliageExtract.cpp), and the instances are only touched again where the
// front end unfolds a cluster into a draw (GeometryPass / batchDepthRuns).
//
// Derived data, never serialised: it is built from the scatter parameters and
// the density mask, exactly like cachedInstances. It is immutable once built and
// shared by `shared_ptr`, so a RenderWorld that outlives a re-scatter (a frame
// copy, a retained world) keeps reading the matrices it was extracted from.
// A plant's yaw and scale as the store keeps them (FoliageStore::pose): quantized once at scatter time.
namespace FoliagePose {
inline uint32_t yawBits(float rotY)
{
    const float turn = rotY * (1.0f / 6.2831853f);
    return static_cast<uint32_t>(static_cast<int64_t>(std::lround((turn - std::floor(turn)) * 65536.0f)) & 0xFFFF);
}
inline float    yawOf(uint32_t bits)    { return static_cast<float>(bits & 0xFFFFu) * (6.2831853f / 65536.0f); }
inline uint32_t scaleBits(float s)      { return glm::packHalf1x16(s); }
inline float    scaleOf(uint32_t bits)  { return glm::unpackHalf1x16(static_cast<uint16_t>(bits & 0xFFFFu)); }
}

struct FoliageBucket {
    uint32_t first = 0;       // this bucket's instances: FoliageStore::local[first, first + count)
    uint32_t count = 0;
    HE::AABB localBounds;     // of the instance ORIGINS, terrain-local — not of the meshes
};

struct FoliageStore {
    // Instance matrices RELATIVE TO THE TERRAIN ENTITY (position and height as the
    // scatter found them, no terrain offset), grouped by bucket. Inside a bucket the
    // scatter's own order is kept, so a prefix of a bucket is an even thinning.
    std::vector<glm::mat4>     local;
    // The same plants as 16 bytes each, in the same order (the GPU path's store, gpu-driven step 8): x, y, z as float
    // bits, then the yaw as 16 bits of a turn (low half) and the scale as a half float (high half). `local` is built
    // from exactly these values (FoliagePose), so both paths draw the same plant. Empty for a store built by hand.
    std::vector<glm::uvec4>    pose;
    std::vector<FoliageBucket> buckets;   // non-empty buckets only, row-major (z outer, x inner)
    float                      bucketSize = 32.0f;   // what the layer ASKED for
    float                      edge       = 32.0f;   // the grid's real cell size in metres (coarser on a huge terrain)
    int                        gridX = 0;
    int                        gridZ = 0;
};
