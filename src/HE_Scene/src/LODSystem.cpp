#include "HorizonScene/LODSystem.h"
#include <cstdint>
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/Components/LODComponent.h"
#include "HorizonScene/Components/MeshComponent.h"
#include "HorizonScene/Components/MaterialComponent.h"
#include "HorizonScene/Components/HierarchyComponent.h"
#include "HorizonScene/Components/TransformComponent.h"
#include "HorizonScene/TransformHierarchy.h"   // worldPositionOf — see update()
#include "HorizonScene/AutoLodApply.h"        // fillLodComponent — the asset's levels as a chain
#include "HorizonScene/SceneSystems.h"        // collectLoadRefs — what must stay when a level goes
#include <ContentManager/ClusterMesh.h>     // clusterLodActive
#include <ContentManager/ContentManager.h>
#include <Diagnostics/EngineProfiler.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Finer-level switch happens at this fraction of the level's maxDistance (see update()).
static constexpr float kLodFinerHysteresis = 0.95f;

// A streamed level is asked for this much beyond its band, so that it is there when the band begins.
static constexpr float kPrefetchFar = 1.25f, kPrefetchNear = 0.8f;

namespace
{
std::atomic<bool>& levelStreaming()
{
    static std::atomic<bool> on{ [] { const char* e = std::getenv("HE_LOD_STREAM"); return !(e && *e == '0'); }() };
    return on;
}

// The levels a world has wanted, by mesh: in the registry's context, so they go with the world.
struct LevelStream
{
    struct Entry
    {
        double   lastWanted = 0.0;
        bool     asked      = false;    // a load of ours is, or was, on its way
        bool     failed     = false;    // it came to nothing: not asked again until content changes
        uint64_t epoch      = 0;        // ContentManager::contentEpoch it failed at
    };
    std::unordered_map<HE::UUID, Entry> entries;
    HE::CancelToken                     token = HE::CancelToken::create();
    double                              nextRelease = 0.0;

    LevelStream() = default;
    LevelStream(LevelStream&&) = default;
    LevelStream& operator=(LevelStream&&) = default;
    ~LevelStream() { token.cancel(); }

    void want(ContentManager& cm, const HE::UUID& id, double now)
    {
        Entry& e = entries[id];
        e.lastWanted = now;
        if (cm.isLoaded(id)) { e.asked = e.failed = false; return; }
        if (cm.isLoadPending(id)) { e.asked = true; return; }
        if (e.asked) { e.asked = false; e.failed = true; e.epoch = cm.contentEpoch(); }
        if (e.failed && e.epoch == cm.contentEpoch()) return;
        e.failed = false;
        e.asked  = true;
        HE::AsyncLoadOptions options;
        options.cancel = token;
        cm.loadAssetAsync(id, {}, options);
    }
};

// Asks for every streamed level whose band (with its margins) the entity stands in.
void wantLevels(LevelStream& s, const LODComponent& lod, float dist, ContentManager& cm, double now)
{
    float from = 0.0f;
    for (const LODLevel& l : lod.levels)
    {
        if (dist >= from * kPrefetchNear && dist <= l.maxDistance * kPrefetchFar && LODSystem::isStreamedLevel(lod, l.meshId, cm))
            s.want(cm, l.meshId, now);
        from = l.maxDistance;
    }
}

// The level drawn while `chosen` is not there: the next coarser one that is, else the next finer; `chosen` when none is.
uint8_t standIn(const LODComponent& lod, uint8_t chosen, const ContentManager& cm)
{
    for (size_t i = chosen + size_t(1); i < lod.levels.size(); ++i)
        if (cm.isLoaded(lod.levels[i].meshId)) return static_cast<uint8_t>(i);
    for (size_t i = chosen; i-- > 0;)
        if (cm.isLoaded(lod.levels[i].meshId)) return static_cast<uint8_t>(i);
    return chosen;
}

// Unloads what nothing has wanted for a while. Looked at once a second: every release makes the renderer draw its
// kept shadows again, so they go together.
std::vector<HE::UUID> releaseLevels(HorizonWorld& world, LevelStream& s, ContentManager& cm, double now)
{
    std::vector<HE::UUID> gone;
    if (now < s.nextRelease) return gone;
    s.nextRelease = now + 1.0;
    std::vector<HE::UUID> old;
    for (const auto& [id, e] : s.entries)
        if (now - e.lastWanted > LODSystem::kLevelReleaseSeconds && !cm.isLoadPending(id)) old.push_back(id);
    if (old.empty()) return gone;
    // Something else may name the same mesh (an entity without levels, a foliage layer), or still draw it.
    std::unordered_set<HE::UUID> kept;
    for (const HE::UUID& id : SceneSystems::collectLoadRefs(world, cm)) kept.insert(id);
    for (auto [e, mc] : world.registry().view<MeshComponent>().each()) kept.insert(mc.meshAssetId);
    for (const HE::UUID& id : old)
    {
        if (kept.count(id)) { s.entries[id].lastWanted = now; continue; }
        LODSystem::unloadMesh(cm, id, gone);   // false: gone already, or pinned by somebody whose it is then
        s.entries.erase(id);
    }
    return gone;
}

std::vector<HE::UUID> updateLevels(HorizonWorld& world, const glm::vec3& cameraPos, ContentManager* cm, double now);
} // namespace

bool LODSystem::isStreamedLevel(const LODComponent& lod, const HE::UUID& meshId, const ContentManager& cm)
{
    if (lod.fromAsset || lod.levels.size() < 3 || meshId == HE::UUID{} || !levelStreaming().load(std::memory_order_relaxed)) return false;
    if (meshId == lod.levels.front().meshId || meshId == lod.levels.back().meshId) return false;
    const bool ours = std::any_of(lod.levels.begin(), lod.levels.end(), [&](const LODLevel& l) { return l.meshId == meshId; });
    return ours && cm.storedBytes(meshId) >= kStreamedLevelBytes;
}

void LODSystem::setLevelStreaming(bool on) { levelStreaming().store(on, std::memory_order_relaxed); }

bool LODSystem::unloadMesh(ContentManager& cm, const HE::UUID& id, std::vector<HE::UUID>& gone)
{
    // Engine built-ins (small hi word, DefaultAssets.h) are what the renderer falls back to; a mesh made at run time
    // could not come back.
    const StaticMeshAsset* mesh = id.hi >= 0x100000000ULL ? cm.getStaticMesh(id) : nullptr;
    if (!mesh || !cm.canReload(id)) return false;
    std::vector<HE::UUID> ids{ id };
    for (const StaticMeshAsset::Lod& l : mesh->lods) ids.push_back(l.id);
    if (!cm.unloadAsset(id)) return false;
    gone.insert(gone.end(), ids.begin(), ids.end());
    return true;
}

void LODSystem::update(HorizonWorld& world, const glm::vec3& cameraPos) { updateLevels(world, cameraPos, nullptr, 0.0); }

std::vector<HE::UUID> LODSystem::update(HorizonWorld& world, const glm::vec3& cameraPos, ContentManager& cm, double now)
{
    return updateLevels(world, cameraPos, &cm, now);
}

namespace
{
std::vector<HE::UUID> updateLevels(HorizonWorld& world, const glm::vec3& cameraPos, ContentManager* cm, double now)
{
    auto& registry = world.registry();
    LevelStream* stream = nullptr;
    if (cm)
    {
        stream = registry.ctx().find<LevelStream>();
        if (!stream) stream = &registry.ctx().emplace<LevelStream>();
    }

    // The last parent's world matrix. LOD entities come in runs of siblings (a
    // terrain's chunk grid is created in one go), and nothing in this function
    // moves a transform, so the parent chain is composed once per run instead of
    // once per chunk (SCN-402). Exact: worldMatrixOf folds the chain top-down
    // from the identity, so worldMatrixOf(parent) * local is the same product,
    // in the same order, that worldMatrixOf(child) would compute.
    entt::entity parentSeen     = entt::null;
    bool         parentComposed = false;   // parentWorld holds parentSeen's matrix
    glm::mat4    parentWorld { 1.0f };

    // Asset-mirrored levels whose entity was given another mesh since (the Details
    // panel, a script): the levels are not this mesh's any more, so they go rather
    // than swap the old mesh back in. Removed after the walk.
    std::vector<entt::entity> stale;
    auto view = registry.view<LODComponent, MeshComponent>();
    for (auto [entity, lod, mesh] : view.each())
    {
        if (lod.levels.empty()) continue;
        if (lod.fromAsset)
        {
            bool ours = false;
            for (const LODLevel& l : lod.levels) ours = ours || l.meshId == mesh.meshAssetId;
            if (!ours) { stale.push_back(entity); continue; }
        }

        // Use the WORLD position, not the local one — terrain chunks are children,
        // so their local position is a per-chunk offset; only the world position
        // gives the right per-chunk camera distance.
        //
        // Composed from the parent chain rather than read out of tc.worldMatrix.
        // That matrix is only as fresh as the last propagateTransforms, and NOTHING
        // in SceneSystems::tickWorld runs one: for an entity created this frame it
        // is still the identity. A system that creates a grid of entities earlier in
        // the same tick is exactly that case: LOD would measure every one of them
        // from the world origin, settle on one level for all, then pop a frame later.
        //
        // Identity-safe: an entity without a TransformComponent answers (0,0,0),
        // the same fallback this had before.
        const auto*        h      = registry.try_get<HierarchyComponent>(entity);
        const entt::entity parent = h ? h->parent : entt::null;
        glm::vec3 pos;
        if (parent == entt::null || parent == world.rootEntity())
        {
            // Top level: the walk would be this one product (identity times the
            // local matrix), so it is written out instead of walked.
            const auto* tc = registry.try_get<TransformComponent>(entity);
            pos = tc ? glm::vec3((glm::mat4(1.0f) * HE::cachedLocalMatrix(*tc))[3]) : glm::vec3(0.0f);
        }
        else if (parent != parentSeen)
        {
            // A new parent may be a one-off (LOD entities of many parents,
            // interleaved): walking the chain as before costs nothing extra, and
            // the parent's matrix is only composed once a second sibling follows.
            pos = HE::worldPositionOf(world, entity);
            parentSeen     = parent;
            parentComposed = false;
        }
        else
        {
            if (!parentComposed)
            {
                parentWorld    = HE::worldMatrixOf(world, parent);   // identity for an invalid one, as in the walk
                parentComposed = true;
            }
            const auto* tc = registry.try_get<TransformComponent>(entity);
            pos = tc ? glm::vec3((parentWorld * HE::cachedLocalMatrix(*tc))[3]) : glm::vec3(parentWorld[3]);
        }

        const float dist = glm::distance(cameraPos, pos);

        uint8_t  chosen   = static_cast<uint8_t>(lod.levels.size() - 1);
        HE::UUID chosenId = lod.levels[chosen].meshId;
        if (lod.refinedMeshId != HE::UUID{} && dist <= lod.refinedMaxDistance)
        {
            chosen   = LODComponent::kRefined;   // finer than levels[0]
            chosenId = lod.refinedMeshId;
        }
        else
        {
            for (uint8_t i = 0; i < static_cast<uint8_t>(lod.levels.size()); ++i)
            {
                if (dist <= lod.levels[i].maxDistance)
                {
                    chosen   = i;
                    chosenId = lod.levels[i].meshId;
                    break;
                }
            }
        }
        // Hysteresis towards the FINER level: a camera hovering at a ring boundary
        // flipped the chunk (and, through the seam stitcher, its four neighbours) back
        // and forth, and every flip re-copies, re-uploads and re-builds a BVH. Going
        // finer needs the camera a few percent inside the boundary; going coarser stays
        // exact, so no level is ever kept past its own maxDistance by more than the
        // band. Leaving the refined level and entering it are not touched.
        if (chosen != LODComponent::kRefined && lod.current < lod.levels.size() && chosen < lod.current &&
            lod.refinedMeshId == HE::UUID{} && dist > lod.levels[chosen].maxDistance * kLodFinerHysteresis)
        {
            chosen   = lod.current;
            chosenId = lod.levels[chosen].meshId;
        }
        // A level that is not there (streamed, or still loading) is stood in for by one that is. Looked up only where
        // it can be missing: a chain with streamed levels, or a level this entity did not draw last time.
        if (cm && !lod.fromAsset && chosen != LODComponent::kRefined && lod.stitchedMeshId == HE::UUID{})
        {
            if (lod.streams) wantLevels(*stream, lod, dist, *cm, now);
            if ((lod.streams || chosen != lod.current || chosenId != mesh.meshAssetId) && !cm->isLoaded(chosenId) && cm->canReload(chosenId))
            {
                stream->want(*cm, chosenId, now);
                chosen   = standIn(lod, chosen, *cm);
                chosenId = lod.levels[chosen].meshId;
            }
        }
        if (lod.stitchedMeshId != HE::UUID{} && lod.stitchedLevel == chosen)
            chosenId = lod.stitchedMeshId;

        if (lod.current != chosen || mesh.meshAssetId != chosenId)
        {
            meshStreamCounters().lodSwitches.fetch_add(1, std::memory_order_relaxed);
            lod.current        = chosen;
            mesh.meshAssetId   = chosenId;
            mesh.dirty         = true;
        }
    }
    for (entt::entity e : stale) registry.remove<LODComponent>(e);
    return stream ? releaseLevels(world, *stream, *cm, now) : std::vector<HE::UUID>{};
}
} // namespace

namespace
{
// The asset's levels as the chain AutoLodApply fills a component from.
std::vector<HE::AutoLodApply::Level> chainOf(const StaticMeshAsset& m)
{
    std::vector<HE::AutoLodApply::Level> chain;
    for (const StaticMeshAsset::Lod& l : m.lods) chain.push_back({ l.id, l.worldError });
    return chain;
}

bool sameLevels(const LODComponent& lod, const StaticMeshAsset& m)
{
    if (lod.levels.size() != m.lods.size() + 1) return false;
    for (size_t i = 0; i < m.lods.size(); ++i)
        if (!(lod.levels[i + 1].meshId == m.lods[i].id)) return false;
    return true;
}

// Every level resident; the missing ones are asked for (a pak streams them).
bool levelsResident(ContentManager& cm, const StaticMeshAsset& m)
{
    std::vector<HE::UUID> missing;
    for (const StaticMeshAsset::Lod& l : m.lods)
        if (!cm.isLoaded(l.id)) missing.push_back(l.id);
    for (const HE::UUID& id : missing) cm.loadAssetAsync(id);
    return missing.empty();
}

float largestScale(const entt::registry& reg, entt::entity e)
{
    const auto* tc = reg.try_get<TransformComponent>(e);
    if (!tc) return 1.0f;
    return std::max({ std::abs(tc->scale.x), std::abs(tc->scale.y), std::abs(tc->scale.z) });
}

struct BindGate
{
    uint64_t epoch    = ~0ull;
    size_t   meshes   = ~size_t(0);
    int      countdown = 0;
};
} // namespace

// Whether the renderer draws the entity's mesh from its cluster DAG at every distance: cluster LOD on
// (HE::clusterLodActive) and every material it draws with opaque, without WPO and not Masked, the condition of a cluster
// bucket (MetalRenderer::SelectClusters; a translucent one is no camera bucket at all). Per slot: the entity's
// slot override, else its whole-mesh override, else the slot's own. shortcut: a loose asset's material by path alone
// (materialId {}) counts as built-in; a graph material reached only by path keeps the mesh at LOD0 without clusters.
static bool drawsClusters(const StaticMeshAsset& m, const MaterialComponent* mc, const ContentManager& cm)
{
    if (m.clusters.empty() || !HE::clusterLodActive().load(std::memory_order_relaxed)) return false;
    auto plain = [&](const HE::UUID& id) {
        const MaterialAsset* a = id == HE::UUID{} ? nullptr : cm.getMaterial(id);
        return !a || (a->customShaderVertGlsl.empty() && a->blendMode == 0 && a->opacity >= 1.0f);
    };
    const HE::UUID whole = mc ? mc->materialAssetId : HE::UUID{};
    if (m.sections.empty())
        return plain(mc && mc->slotOverride(0) != HE::UUID{} ? mc->slotOverride(0) : whole != HE::UUID{} ? whole : m.materialId);
    for (size_t k = 0; k < m.sections.size(); ++k)
    {
        const HE::UUID slot = mc ? mc->slotOverride(static_cast<int32_t>(k)) : HE::UUID{};
        const HE::UUID own  = m.sections[k].materialId != HE::UUID{} ? m.sections[k].materialId : m.materialId;
        if (!plain(slot != HE::UUID{} ? slot : whole != HE::UUID{} ? whole : own)) return false;
    }
    return true;
}

// The asset's own levels, unless its cluster DAG draws every distance.
static bool assetLevels(const StaticMeshAsset& m, const MaterialComponent* mc, const ContentManager& cm)
{
    return !m.lods.empty() && !drawsClusters(m, mc, cm);
}

void LODSystem::bindAssetLevels(HorizonWorld& world, ContentManager& cm)
{
    auto& reg = world.registry();
    // Per registry: the editor's world and a play session's tick side by side.
    static std::unordered_map<const entt::registry*, BindGate> s_gates;
    BindGate& gate = s_gates[&reg];
    const auto* meshPool = std::as_const(reg).storage<MeshComponent>();
    const size_t meshes  = meshPool ? meshPool->size() : 0;
    if (gate.epoch == cm.contentEpoch() && gate.meshes == meshes && --gate.countdown > 0) return;
    gate.epoch     = cm.contentEpoch();
    gate.meshes    = meshes;
    gate.countdown = 30;   // also every 30 ticks: a level streaming in, a mesh swapped on an entity

    const HE::LodScreenMetrics screen;
    // Keep the mirrored ones in step with their asset.
    std::vector<entt::entity> unbind;
    for (auto [e, lod, mc] : reg.view<LODComponent, MeshComponent>().each())
    {
        lod.streams = std::any_of(lod.levels.begin(), lod.levels.end(),
                                  [&](const LODLevel& l) { return isStreamedLevel(lod, l.meshId, cm); });
        if (!lod.fromAsset || lod.levels.empty()) continue;
        const HE::UUID base = lod.levels[0].meshId;
        const StaticMeshAsset* m = cm.getStaticMesh(base);
        if (!m || !assetLevels(*m, reg.try_get<MaterialComponent>(e), cm)) { mc.meshAssetId = base; mc.dirty = true; unbind.push_back(e); continue; }
        if (sameLevels(lod, *m) || !levelsResident(cm, *m)) continue;
        const auto chain = chainOf(*m);
        HE::AutoLodApply::fillLodComponent(lod, base, chain, screen, largestScale(reg, e));
        lod.fromAsset  = true;
        mc.meshAssetId = base;
        mc.dirty       = true;
    }
    for (entt::entity e : unbind) reg.remove<LODComponent>(e);

    // Bind the ones that have none.
    std::vector<std::pair<entt::entity, HE::UUID>> bind;
    for (auto [e, mc] : reg.view<MeshComponent>(entt::exclude<LODComponent>).each())
    {
        const StaticMeshAsset* m = cm.getStaticMesh(mc.meshAssetId);
        if (m && assetLevels(*m, reg.try_get<MaterialComponent>(e), cm) && levelsResident(cm, *m)) bind.emplace_back(e, mc.meshAssetId);
    }
    for (const auto& [e, base] : bind)
    {
        const StaticMeshAsset* m = cm.getStaticMesh(base);
        if (!m) continue;
        LODComponent lod;
        HE::AutoLodApply::fillLodComponent(lod, base, chainOf(*m), screen, largestScale(reg, e));
        lod.fromAsset = true;
        reg.emplace<LODComponent>(e, std::move(lod));
    }
}
