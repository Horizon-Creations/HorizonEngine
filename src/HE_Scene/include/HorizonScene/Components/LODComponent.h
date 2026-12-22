#pragma once
#include <cstdint>
#include <Types/UUID.h>
#include <vector>
#include <limits>

struct LODLevel {
    HE::UUID meshId;
    float    maxDistance = std::numeric_limits<float>::max();
    // Optional: drawn INSTEAD of the entity's material while this level is the chosen one. A terrain chunk's far
    // levels carry the baked far-landscape material here when the export packed one (HorizonScene/LandscapeHlod.h);
    // a null id means the entity's own material, which is every level of every other entity. Runtime only.
    HE::UUID materialId{};
    // Optional: the mesh that casts the shadow while this level is drawn, instead of the level itself. A tree
    // that shows every leaf up close needs a hundredth of them for its shadow. It wears the entity's materials
    // the way a level does, else its own. A null id means the level casts its own shadow, and so does a mesh
    // with Masked materials on a backend whose shadow pass cannot cut their holes (all but D3D12 today).
    HE::UUID shadowMeshId{};
};

// Attaches LOD levels to a mesh entity. Levels must be sorted by maxDistance
// (nearest first). LODSystem::update() picks the first level whose maxDistance
// >= camera distance and writes its meshId into MeshComponent::meshAssetId.
struct LODComponent {
    std::vector<LODLevel> levels;
    uint8_t               current = 0; // index of currently active level

    // Optional level FINER than levels[0], chosen first when the camera is
    // within refinedMaxDistance (terrain tessellation). Kept OUT of `levels` on
    // purpose: navigation, physics, the extractor and the editor read
    // levels[0] as "the full-detail mesh", and that has to stay LOD0 rather
    // than a displaced, many-times-denser runtime mesh. Runtime only, never
    // serialised. current == kRefined while it is the drawn one.
    static constexpr uint8_t kRefined = 0xFF;
    HE::UUID              refinedMeshId{};
    float                 refinedMaxDistance = 0.0f;

    // Optional stand-in for ONE level: drawn instead of that level's mesh
    // while it is the chosen one (current == stitchedLevel, kRefined
    // included): a copy whose edges follow a coarser neighbour. LODSystem only
    // honours it, so it does not swap the copy back to the plain level every
    // tick. Runtime only, never serialised; a null id means none.
    HE::UUID              stitchedMeshId{};
    uint8_t               stitchedLevel = 0;

    // The levels are the mesh asset's own (StaticMeshAsset::lods), put here by
    // LODSystem::bindAssetLevels for an entity nobody gave levels by hand. Runtime
    // only, never serialised: they follow the asset — regenerated levels, or none —
    // and the component goes away with them.
    bool                  fromAsset = false;
};
