#pragma once

#include <Math/Math.h>

struct TerrainComponent;
struct FoliageLayer;

namespace FoliageSystem {
    // Scatters ONE layer over a terrain: clears the layer's cachedInstances and store and fills them. `origin` is the terrain's
    // world position; the instances in `store` are terrain-local, centred on the terrain, sorted into a grid of buckets. A
    // layer's painted densityMask (see FoliagePaint) thins its scatter per spot and keeps erased areas empty; without one the
    // layer is uniform. Used per tile by the world-scale landscape, with the tile converted into a TerrainComponent.
    void scatterLayer(const TerrainComponent& terrain, const glm::vec3& origin, FoliageLayer& layer);
}
