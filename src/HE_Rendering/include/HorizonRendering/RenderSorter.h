#pragma once
#include "../HE_RENDERING_API.h"
#include "CommandBuffer.h"
#include "RenderWorld.h"
#include <cstdint>
#include <cstring>
#include <vector>

class ContentManager;

class HE_RENDERING_API RenderSorter {
public:
    void sort(const RenderWorld&          world,
              const std::vector<uint8_t>& visible,
              std::vector<uint32_t>&      outSortedIndices);

    // Grouped by the mesh that casts the shadow (then by RenderObject::shadowCaster) only, in
    // object order within a group: for a depth-only pass (a shadow cascade), where the draw order cannot change the depth written and front-to-back buys
    // nothing worth reading every object's transform for (audit lever 4).
    void sortByMesh(const RenderWorld&          world,
                    const std::vector<uint8_t>& visible,
                    std::vector<uint32_t>&      outSortedIndices);

    // ── Transparency (shared by every backend's draw loop) ───────────────────
    // A draw counts as opaque only at (effectively) full opacity. The epsilon
    // keeps 1.0f-rounding noise out of the blended pass, which costs a depth
    // write and a back-to-front sort per draw.
    static constexpr float kOpaqueOpacityThreshold = 0.999f;

    // The opacity actually rendered: the resolved material opacity times the
    // per-instance tint alpha (particle alpha-over-life, foliage fades, ...).
    // Classifying on dc.opacity ALONE misses tint-driven translucency and draws a
    // fading particle in the opaque pass.
    static float effectiveOpacity(const DrawCall& dc)
    {
        return dc.opacity * dc.instanceTint.a;
    }
    static bool isTransparent(const DrawCall& dc)
    {
        return effectiveOpacity(dc) < kOpaqueOpacityThreshold;
    }

    // Sort key for the blended pass: SQUARED distance from the camera to the
    // draw's world origin. Squared, not the true length — sqrt is monotonic, so
    // the resulting order is identical, and skipping it keeps the key exact.
    static float backToFrontKey(const glm::mat4& transform, const glm::vec3& camPos)
    {
        const glm::vec3 d = glm::vec3(transform[3]) - camPos;
        return glm::dot(d, d);
    }

    // Blended draw order, the one rule every backend sorts its blended draws by: the
    // lower sort priority first (MaterialAsset::sortPriority, a setting of the material's
    // Output node), back to front within one priority. A material that lies ON a big
    // translucent surface — foam and spray on water — asks for a higher priority than
    // that surface's material: a lake's draw origin is its middle, which can be nearer
    // the camera than the rock at its far shore, and would blend over that rock's foam.
    static bool blendedBefore(int8_t prioA, float distSqA, int8_t prioB, float distSqB)
    {
        return prioA != prioB ? prioA < prioB : distSqA > distSqB;
    }
    // The material's sort priority, 0 when it is not resident (or none is given).
    static int8_t materialSortPriority(const ContentManager* cm, const HE::UUID& materialId);
    // A draw's: its material's, but a backdrop (RenderObject::backdrop) comes before everything. Its origin is the middle of a sheet
    // kilometres wide and says nothing about what lies in front of it: smoke over the shore would be painted over by the sea behind it.
    static int8_t drawSortPriority(const ContentManager* cm, const DrawCall& dc)
    {
        return dc.backdrop ? int8_t(-128) : materialSortPriority(cm, dc.materialAssetId);
    }

    // Split a frame's draw calls into the opaque and the blended pass, preserving
    // record order within each (the opaque pass relies on that for its
    // same-mesh/same-material batching).
    //
    // sectionAware says whether the caller draws DrawCall::indexOffset/indexCount
    // or the whole index buffer per draw. Since the section port every backend
    // that collects through here (D3D11, D3D12, Vulkan) is section-aware and
    // passes true; the default stays the conservative guard for a caller that
    // says nothing. A section-UNAWARE backend must not see a multi-section
    // mesh's second, third… slot — each would repaint the entire mesh in
    // another material — so the default drops sectionIndex > 0 and hands it
    // slot 0 alone: one draw, the mesh's own material, as before sections
    // existed. A section-aware backend gets every slot. Whole-mesh draws
    // (sectionIndex -1) and a one-section mesh (never sectionIndex > 0) pass
    // either way.
    static void partitionByOpacity(const std::vector<DrawCall>&  drawCalls,
                                   std::vector<const DrawCall*>& outOpaque,
                                   std::vector<const DrawCall*>& outTransparent,
                                   bool                          sectionAware = false);

    // Order the blended pass back-to-front (farthest first) so alpha compositing
    // is correct. std::sort is NOT stable, so draws at exactly equal distance may
    // come out in either order — that has always been true of every backend copy
    // and is deliberately not "fixed" here: making it stable would change the
    // existing draw order on equal-depth ties. With a ContentManager the materials'
    // sort priorities come first (blendedBefore); without one every draw is priority 0.
    static void sortBackToFront(std::vector<const DrawCall*>& transparent,
                                const glm::vec3&              camPos,
                                const ContentManager*         cm = nullptr);

    // ── Depth-only batching (shadow layers, SSAO / GI pre-passes) ───────────
    // The shadow passes on GL and Metal cull + sort per light view themselves,
    // and Metal's SSAO position pre-pass and GI G-buffer pre-pass walk the
    // camera-sorted list the same way; all of them used to draw one call per
    // object. A depth-only pass has no material, section, tint or texture
    // input — the only thing that decides whether two objects can share a
    // draw is the mesh. So a run of consecutive same-mesh objects in the
    // sorted list (the sorter already groups by mesh id) collapses into ONE
    // instanced draw over a flat transform array.
    //
    // One run of same-mesh objects: `count` transforms starting at
    // DepthBatchList::transforms[first]. count == 1 is the plain single draw
    // (the backends keep their non-instanced program for it).
    //
    // With `useSpans` set (a backend that reads the matrices in place, Metal) the
    // run's instances are not copied into `transforms`: batch b's are the spans
    // spans[b.spanFirst, b.spanFirst + b.spanCount), `count` matrices in all, read
    // straight from instanceWorldMatrices / RenderObject::transform. Same runs, same
    // order, same bits; `transforms` stays empty.
    struct DepthBatch {
        HE::UUID meshAssetId;
        uint32_t first = 0;
        uint32_t count = 0;
        uint32_t spanFirst = 0;
        uint32_t spanCount = 0;
        int32_t  shadowCaster = -1;   // of the whole run: RenderObject::shadowCaster with ShadowCasters, else ::prepassCaster
    };
    struct DepthBatchList {
        std::vector<DepthBatch>   batches;
        std::vector<glm::mat4>    transforms; // world transforms, batch-contiguous
        std::vector<InstanceSpan> spans;      // useSpans: batch-contiguous spans instead
        bool                      useSpans = false;
        void clear() { batches.clear(); transforms.clear(); spans.clear(); }
        // Batch `b`'s matrices, in whichever form the list was built.
        InstanceRun run(const DepthBatch& b) const
        {
            return InstanceRun(spans.data() + b.spanFirst, useSpans ? b.spanCount : 0,
                               transforms.data() + b.first, b.count);
        }
    };

    // Which per-object opt-out a depth-only pass honours. The flags live on
    // RenderObject (castsShadow / contributesAO); precipitation and particle
    // billboards clear both so thousands of them never reach a depth map or
    // the AO pre-pass. `All` is the GI G-buffer pre-pass on Metal, which has
    // always drawn every visible object (every shaded pixel needs a shadow
    // value, occluder or not).
    enum class DepthFilter : uint8_t {
        ShadowCasters,  // obj.castsShadow
        AoContributors, // obj.contributesAO
        All,
    };

    // Walk `sortedIndices` (a cull + sort of world.objects), drop what the pass
    // never draws — objects the filter rejects and `skipEntity` (the local
    // light's own mesh; kNoOwnerEntity skips nothing) — and form runs of
    // consecutive equal meshAssetId. Filtering happens BEFORE run-forming, so a
    // skipped object in the middle of a run does not split it. With ShadowCasters the
    // mesh is the one that casts the shadow. A run has one caster (DepthBatch::shadowCaster). Only adjacency
    // counts: A,B,A stays three runs; merging non-adjacent objects is the
    // sorter's job, not this one's.
    static void batchDepthRuns(const RenderWorld&           world,
                               const std::vector<uint32_t>& sortedIndices,
                               DepthFilter                  filter,
                               uint32_t                     skipEntity,
                               DepthBatchList&              out);

    // The shadow-pass spelling: batchDepthRuns with DepthFilter::ShadowCasters.
    static void batchDepthCasters(const RenderWorld&           world,
                                  const std::vector<uint32_t>& sortedIndices,
                                  uint32_t                     skipEntity,
                                  DepthBatchList&              out)
    {
        batchDepthRuns(world, sortedIndices, DepthFilter::ShadowCasters, skipEntity, out);
    }

    // HE_DEPTH_INSTANCING=0 sends the instanced depth-only draws of D3D11, D3D12
    // and Vulkan (shadow runs, SSAO + GI pre-pass batches) back to the
    // per-object loop — the A/B for a hardware smoke test, the same role
    // HE_MTL_INSTANCING plays on Metal. Read once per process.
    static bool depthInstancingEnabled();

    // HE_INSTANCE_SPANS=0 makes every backend copy a run's instances per pass again instead of
    // reading them in place (GeometryPass::setInstanceSpans, DepthBatchList::useSpans): the A/B
    // switch, same bits either way. HE_MTL_PARALLEL_SHADOW=0 prepares the shadow views one after
    // the other instead of side by side (the name is Metal's, every backend honours it). Read once.
    static bool instanceSpansEnabled();
    static bool parallelShadowViewsEnabled();

    // Write `count` instance records of two matrices each ({mvp, model} on D3D11, D3D12 and Vulkan;
    // fill(k, pair) sets pair[0] and pair[1]) to `dst`, the one loop behind every instanced depth draw
    // of those backends. A big batch (a foliage cluster's thousands of plants) goes wide on the job
    // system's workers like RenderWorld::writeInstancePieces does, a small one stays on the caller;
    // the records are the same either way, so `fill` must be a pure function of k.
    template <class Fill>
    static void fillInstancePairs(uint8_t* dst, uint32_t count, Fill&& fill)
    {
        auto one = [dst, &fill](size_t k)
        {
            glm::mat4 pair[2];
            fill(static_cast<uint32_t>(k), pair);
            std::memcpy(dst + k * sizeof(pair), pair, sizeof(pair));
        };
        if (count >= RenderWorld::kParallelUnfoldMin && RenderWorld::parallelUnfoldEnabled())
            parallel_for(count, one, "FillInstancePairs", RenderWorld::kInstancePieceMax);
        else
            for (uint32_t k = 0; k < count; ++k) one(k);
    }

    // The same records for a run's matrices (DrawCall::instanceRun, DepthBatchList::run):
    // fill(model, pair) sets pair[0] and pair[1] from one matrix. A span after the other,
    // each wide when it is big, so one foliage cluster in place goes as wide as a copy did.
    template <class Fill>
    static void fillInstancePairs(uint8_t* dst, const InstanceRun& run, Fill&& fill)
    {
        for (const InstanceSpan& s : run)
        {
            const glm::mat4* src = s.src;
            fillInstancePairs(dst, s.n, [src, &fill](uint32_t k, glm::mat4* pair) { fill(src[k], pair); });
            dst += static_cast<size_t>(s.n) * 2 * sizeof(glm::mat4);
        }
    }

    // The run's matrices into a ring or mapped buffer, `stride` bytes apart (64 = back to back;
    // a node-graph material's instance record has its model after the first 64 bytes: pass
    // dst + 64 and stride 128). Wide from kParallelUnfoldMin on, like fillInstancePairs.
    static void copyInstanceModels(uint8_t* dst, size_t stride, const InstanceRun& run)
    {
        for (const InstanceSpan& s : run)
        {
            const glm::mat4* src = s.src;
            auto one = [dst, stride, src](size_t k) { std::memcpy(dst + k * stride, src + k, sizeof(glm::mat4)); };
            if (s.n >= RenderWorld::kParallelUnfoldMin && RenderWorld::parallelUnfoldEnabled())
                parallel_for(s.n, one, "CopyInstanceModels", RenderWorld::kInstancePieceMax);
            else
                for (uint32_t k = 0; k < s.n; ++k) one(k);
            dst += static_cast<size_t>(s.n) * stride;
        }
    }

    // HE_GRAPH_INSTANCING=0 sends a batch of a node-graph material back to the
    // per-instance loop with the material's plain program, instead of one draw
    // with its instanced twin (MaterialShaderLibrary::standardVertexInstanced /
    // customVertexInstanced, Thema 182 2e). The same-binary A/B for that path,
    // on every backend that has it. Read once per process.
    static bool graphInstancingEnabled();

private:
    // Precomputed per-object sort key so the O(n log n) comparator never has to
    // recompute camera distance or extract a matrix column. Reused across frames
    // to avoid reallocating every frame.
    struct SortKey {
        uint64_t meshHi;
        uint64_t meshLo;
        float    distSq;
        uint32_t index;
    };
    std::vector<SortKey> m_keys;
    // sortByMesh's scratch: the visible objects, their mesh as a dense id, the open-addressing
    // table that hands the ids out, and the counting sort's buckets.
    struct MeshSlot { uint64_t hi, lo; int32_t caster; uint32_t dense; bool used; };
    std::vector<uint32_t> m_visible, m_denseOf, m_rankOfDense, m_bucket;
    std::vector<MeshSlot> m_meshTable;
};
