#pragma once
#include "../HE_RENDERING_API.h"
#include <Types/Handle.h>
#include <Types/UUID.h>
#include <Math/Math.h>
#include <cstring>
#include <vector>
#include <cstdint>

// `n` world matrices at `src`, read in place: a run's instances without copying them
// (RenderSorter::DepthBatchList::useSpans, GeometryPass::setInstanceSpans). For a
// cluster `src` points into instanceWorldMatrices(block) (RenderWorld.h), for an
// ordinary object at its RenderObject::transform; valid while the RenderWorld and
// the frame last.
struct InstanceSpan {
    const glm::mat4* src = nullptr;
    uint32_t         n   = 0;
};

// A run's matrices as spans, whichever form the run carries: its own spans, or the one
// copied list as a single span. What a backend that reads both forms loops over, so the
// copying and the in-place form share every reader (DrawCall::run, DepthBatchList::run).
class InstanceRun {
public:
    InstanceRun(const InstanceSpan* spans, size_t nSpans, const glm::mat4* copied, uint32_t count)
        : m_spans(nSpans ? spans : nullptr), m_nSpans(nSpans), m_one{ copied, count }, m_total(count) {}
    const InstanceSpan* begin() const { return m_spans ? m_spans : &m_one; }
    const InstanceSpan* end() const { return m_spans ? m_spans + m_nSpans : &m_one + 1; }
    uint32_t size() const { return m_total; }
    template <class Fn>
    void forEach(Fn&& fn) const
    {
        for (const InstanceSpan& s : *this)
            for (uint32_t i = 0; i < s.n; ++i) fn(s.src[i]);
    }
private:
    const InstanceSpan* m_spans;
    size_t              m_nSpans;
    InstanceSpan        m_one;
    uint32_t            m_total;
};

// A single draw recorded by a render pass and replayed by the backend.
//
// Until the RenderResourceManager (3.7) resolves UUIDs to RenderHandles at
// extract time, the backends look meshes up by meshAssetId — the same path
// the immediate submission loop used. The RenderHandle fields are carried
// through for the future handle-based device path but are currently invalid.
struct DrawCall {
    HE::UUID     meshAssetId;                          // backend resolves → GPU mesh
    HE::UUID     materialAssetId;                       // optional material override (null = mesh's own)
    RenderHandle mesh          = RenderHandle::invalid();
    RenderHandle material      = RenderHandle::invalid();
    // Index range of this draw. indexCount == 0 means "the whole mesh" — the
    // shape every draw had before sections existed and still the only shape a
    // one-section mesh produces. A multi-section mesh arrives as one DrawCall
    // per section (GeometryPass expands RenderObject::sections), each with the
    // section's [indexOffset, indexCount) and its own materialAssetId, and
    // sectionIndex says which slot it is (-1 = whole mesh). Every backend (GL,
    // Metal, D3D11, D3D12, Vulkan) draws per section and applies the range; a
    // backend that did not would have to skip sectionIndex > 0 and draw slot 0
    // whole — see RenderSorter::partitionByOpacity, which still offers that mode.
    uint32_t     indexOffset   = 0;
    uint32_t     indexCount    = 0;
    int32_t      sectionIndex  = -1;
    glm::mat4    transform     = glm::mat4(1.0f);      // first instance (or sole) transform
    uint32_t     instanceCount = 1;
    uint32_t     entityId      = 0;                    // editor picking / debug
    // gpu-driven (HE_GPU_CULL=1): a GPU cull bucket's draw, its instances and count in the cull's output and indirect
    // arguments, entry gpuArgs (backend-defined). -1: an ordinary draw.
    int32_t      gpuArgs       = -1;
    uint8_t      lod           = 0;
    bool         contributesAO = true;                 // false → skipped by the SSAO prepass
    // See RenderObject::receivesShadow. Shared across the whole batch when
    // instanceTransforms is non-empty: GeometryPass only batches runs that agree
    // on it, so a backend can hand it to the shader once per draw.
    bool         receivesShadow = true;
    // PBR material scalars resolved from MaterialAsset at extract time.
    glm::vec3    baseColor     = { 1.0f, 1.0f, 1.0f };
    float        metallic      = 0.0f;
    float        roughness     = 0.5f;
    float        opacity       = 1.0f;
    // Per-instance tint (see RenderObject::instanceTint) — identity = no-op.
    // Shared across the whole batch when instanceTransforms is non-empty:
    // GeometryPass only batches runs that share this value.
    glm::vec4    instanceTint  = { 1.0f, 1.0f, 1.0f, 1.0f };
    // Non-empty when GeometryPass batched multiple same-mesh+same-material objects.
    // The backend uploads these to the instance VBO and calls glDrawElementsInstanced.
    std::vector<glm::mat4> instanceTransforms;
    // GeometryPass::setInstanceSpans: the batch's instances read in place instead of
    // copied into instanceTransforms (which then stays empty); instanceCount says how
    // many. A backend that turns it on reads instances through forEachInstance /
    // instanceTotal, which serve either form.
    std::vector<InstanceSpan> instanceSpans;
    size_t instanceTotal() const
    {
        return instanceSpans.empty() ? instanceTransforms.size() : static_cast<size_t>(instanceCount);
    }
    template <class Fn>
    void forEachInstance(Fn&& fn) const
    {
        if (instanceSpans.empty()) { for (const glm::mat4& m : instanceTransforms) fn(m); return; }
        for (const InstanceSpan& s : instanceSpans)
            for (uint32_t i = 0; i < s.n; ++i) fn(s.src[i]);
    }
    // The batch's matrices as an InstanceRun (a single object: its own transform is not in it).
    InstanceRun instanceRun() const
    {
        return InstanceRun(instanceSpans.data(), instanceSpans.size(), instanceTransforms.data(),
                           static_cast<uint32_t>(instanceTotal()));
    }
    const glm::mat4& firstInstance() const
    {
        if (!instanceSpans.empty()) return instanceSpans.front().src[0];
        return instanceTransforms.empty() ? transform : instanceTransforms.front();
    }
    // Per-entity node-graph param override: empty = use the material's own
    // shaderParamData; otherwise the FULL merged HeParams block (16 vec4 = 64
    // floats) the backend uploads instead. Objects carrying an override are never
    // batched (each is its own DrawCall), so this is per-draw unambiguous.
    std::vector<float> paramOverride;
    // Landscape layer weightmap (see RenderObject::weightmapTextureId). Objects
    // carrying one are never batched with objects carrying a different one.
    HE::UUID     weightmapTextureId;
};

// A draw call that also carries per-joint bone matrices for GPU skinning.
// The backend binds the skinned shader and uploads boneMatrices as a uniform
// array before issuing the draw.
struct SkinnedDrawCall : DrawCall {
    std::vector<glm::mat4> boneMatrices;  // one per joint; identity = bind pose
};

// Collects the draw calls produced by the render passes for one frame.
// The backend replays drawCalls() after binding its pipeline and per-frame
// state (camera, lights). Cleared and refilled every frame.
class HE_RENDERING_API CommandBuffer {
public:
    void reset();
    void recordDraw(const DrawCall& call);
    void recordDraw(DrawCall&& call);   // keeps the instance list instead of copying it
    void recordSkinnedDraw(const SkinnedDrawCall& call);
    void recordPostProcess();   // signals that a post-process pass ran this frame

    const std::vector<DrawCall>&        drawCalls()        const;
    const std::vector<SkinnedDrawCall>& skinnedDrawCalls() const;
    bool hasPostProcess() const { return m_postProcess; }
    bool empty() const { return m_drawCalls.empty() && m_skinnedDrawCalls.empty(); }

private:
    std::vector<DrawCall>        m_drawCalls;
    std::vector<SkinnedDrawCall> m_skinnedDrawCalls;
    bool                         m_postProcess = false;
};
