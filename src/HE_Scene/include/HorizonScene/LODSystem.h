#pragma once
#include <cstddef>
#include <vector>
#include <glm/glm.hpp>
#include <Types/UUID.h>

class HorizonWorld;
class ContentManager;
struct LODComponent;

namespace LODSystem {
    // ── Levels loaded by distance ────────────────────────────────────────────
    // A heavy level of a hand-made chain is not loaded with its scene but when the
    // camera comes near, and released again when it has left. Until it is there the
    // next coarser resident level is drawn.
    //
    // Never the mesh of levels[0] (physics, navigation, slot names and the editor read
    // it as the entity's mesh whatever the distance), never the last level's (something
    // has to be drawable at once), never a mirrored one (it lives in its base mesh's
    // file), and only from kStreamedLevelBytes stored size on: below that the
    // bookkeeping costs more than the memory. By id, not by index: a chain may name one
    // mesh in several levels. HE_LOD_STREAM=0 loads every level with the scene again.
    constexpr size_t kStreamedLevelBytes = 4u << 20;
    bool isStreamedLevel(const LODComponent& lod, const HE::UUID& meshId, const ContentManager& cm);
    // For a render without scene ticks (the headless dump), where nothing would ask for a level.
    void setLevelStreaming(bool on);

    // Gives every mesh entity whose static mesh carries detail levels in its own
    // asset (StaticMeshAsset::lods) a LODComponent mirroring them (fromAsset),
    // with distances from each level's error at the default screen tolerance and
    // the entity's scale — so a mesh with levels switches them wherever it is
    // used, with nothing set up per entity. Keeps those components in step with
    // the asset (regenerated levels, or none) and leaves hand-made ones alone.
    // Levels that are not resident yet (a pak) are asked for first and bound once
    // they are. Cheap: it runs in full only when content or the mesh entity count
    // changed, or every few dozen calls.
    void bindAssetLevels(HorizonWorld& world, ContentManager& cm);

    // For every entity with LODComponent + MeshComponent:
    // selects the first LOD level whose maxDistance >= dist(entity, cameraPos)
    // and writes its meshId into MeshComponent::meshAssetId.
    void update(HorizonWorld& world, const glm::vec3& cameraPos);

    // The same, with the streamed levels: asks for the ones the camera comes near,
    // draws a resident level meanwhile, unloads the ones nothing has wanted for
    // kLevelReleaseSeconds. Returns the unloaded meshes: the renderer has to drop its
    // copies (IRenderer::InvalidateMesh). `now` in seconds, any steady clock.
    constexpr double kLevelReleaseSeconds = 5.0;
    std::vector<HE::UUID> update(HorizonWorld& world, const glm::vec3& cameraPos, ContentManager& cm, double now);

    // Unloads one static mesh if it can come back (not built in, not made at run time,
    // not pinned), and appends every id the renderer may hold a copy under to `gone`
    // (its own detail levels have ids of their own). False when it stays.
    bool unloadMesh(ContentManager& cm, const HE::UUID& id, std::vector<HE::UUID>& gone);
}
