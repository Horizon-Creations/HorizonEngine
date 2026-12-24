#pragma once
#include <Types/Handle.h>
#include <Types/UUID.h>
#include <Math/Math.h>
#include <Math/AABB.h>
#include <cstdint>
#include <vector>

// One material slot of a multi-section mesh, resolved for drawing: the index
// range straight from MeshSection (Assets.h) and the section's material already
// turned into a UUID (the extractor resolves the loose materialPath; a packed
// asset carries the UUID anyway). Null UUID = the mesh's own material, exactly
// what a draw without any override resolves to.
struct RenderSection {
    uint32_t indexOffset = 0;
    uint32_t indexCount  = 0;
    HE::UUID materialAssetId;
    // PBR scalars of THIS slot's material (HE::resolveWorldMaterialScalars, see
    // MaterialScalars.h); GeometryPass hands them to the section's DrawCall.
    // Defaults = unresolved. Same material ⇒ same scalars, so comparing them
    // below never splits a batch that the material id alone would keep.
    glm::vec3 baseColor = { 1.0f, 1.0f, 1.0f };
    float     metallic  = 0.0f;
    float     roughness = 0.5f;
    float     opacity   = 1.0f;
    bool operator==(const RenderSection&) const = default;
};

// One renderable entity extracted from the ECS world each frame.
// What an object casts its shadow with when that is not simply its own mesh, solid: another mesh
// (LODLevel::shadowMeshId), materials that cut holes (blend mode Masked), or both. Shared by every
// object that casts alike, so a depth batch is one mesh and one of these. The drawn mesh with the holes of its own
// Masked materials is one too: what the camera's pre-passes draw (RenderObject::prepassCaster).
struct ShadowCaster {
    struct Part {
        uint32_t indexOffset = 0;
        uint32_t indexCount  = 0;   // 0 = the whole mesh
        HE::UUID maskedMaterialId;  // null = solid
        bool operator==(const Part&) const = default;
    };
    HE::UUID           meshAssetId;
    std::vector<Part>  parts;        // empty = the whole mesh, solid
    std::vector<float> paramOverride; // RenderObject::paramOverride, empty = the materials' own
    HE::UUID           paramMaterialId; // whose block that is: the entity's whole-mesh material
    // What a part is drawn with: a slot with another material does not take the entity's block (as in GeometryPass).
    const std::vector<float>& paramsOf(const Part& part) const
    {
        static const std::vector<float> none;
        return part.maskedMaterialId == paramMaterialId ? paramOverride : none;
    }
    bool operator==(const ShadowCaster&) const = default;
};

struct RenderObject {
    // Asset identity straight from MeshComponent. Until the
    // RenderResourceManager resolves UUIDs to RenderHandles at extract time,
    // backends use this to look up / lazily upload the GPU mesh.
    HE::UUID     meshAssetId;
    // Optional material override straight from MaterialComponent. When set, the
    // backend resolves it instead of the mesh's embedded material. Null UUID =
    // fall back to the material baked into the mesh asset.
    HE::UUID     materialAssetId;
    // Material slots of a MULTI-section mesh (glTF with several materials),
    // filled by the extractor only when the mesh has more than one section AND
    // the entity's overrides leave something to tell apart: a whole-mesh
    // MaterialComponent override with no per-slot override on top replaces
    // every slot (the Godot material_override rule), so the mesh then draws
    // whole with it, as it always did. The slot materials here are the
    // resolved ones — per-slot override, else whole-mesh override, else the
    // asset's (RenderExtractor::resolveEntitySlots). EMPTY for everything
    // else: a one-section asset, a primitive, terrain — the draw path then is
    // the pre-section one, one draw over the whole index buffer. GeometryPass
    // turns a non-empty list into one DrawCall per section (one SkinnedDrawCall
    // per section for a SkinnedRenderObject); nothing that walks
    // RenderWorld::objects directly (shadow depth, GI instances, picking) needs
    // to know sections exist, the object stays one entity = one entry.
    std::vector<RenderSection> sections;
    RenderHandle meshHandle     = RenderHandle::invalid();
    RenderHandle materialHandle = RenderHandle::invalid();
    glm::mat4    transform      = glm::mat4(1.0f);
    // World-space bounds for culling. Invalid box = never culled, and that is
    // deliberately what the extractor leaves here for a mesh whose real AABB it
    // could not read yet (not resident): culling a large mesh against a small
    // proxy box makes it vanish while plainly in view. Backends fill in the real
    // bounds once the asset resolves. Proxy unit cubes are used only where the
    // size is known to be about right anyway (particles, skinned meshes).
    HE::AABB     worldBounds;
    uint32_t     entityId       = 0;
    uint8_t      lod            = 0;
    // PBR material scalars of materialAssetId. The extractor leaves the
    // defaults; D3D11/D3D12/Vulkan fill them (and each section's) through
    // HE::resolveWorldMaterialScalars before the render graph runs, GL and
    // Metal resolve per draw instead (MaterialScalars.h).
    glm::vec3    baseColor      = { 1.0f, 1.0f, 1.0f };
    float        metallic       = 0.0f;
    float        roughness      = 0.5f;
    float        opacity        = 1.0f;
    // Per-instance tint multiplied into the resolved material color/opacity at
    // draw time (rgb multiplies baseColor, a multiplies opacity) — identity
    // (1,1,1,1) is a complete no-op, so this only affects objects that actually
    // set it. Used for particle color/alpha-over-life (RenderExtractor resolves
    // it from ParticleEmitterConfig's Start/End Color/Alpha + each particle's
    // lifetime fraction); free for other per-instance-varying-appearance needs
    // later. GeometryPass only batches same-mesh+same-material runs that ALSO
    // share this value, so a shared DrawCall::instanceTint is always correct.
    glm::vec4    instanceTint   = { 1.0f, 1.0f, 1.0f, 1.0f };
    // Cheap-billboard opt-outs. Precipitation/particles set these false so thousands of
    // them skip the per-object shadow-map depth pass and the SSAO position prepass (where
    // they are NOT instanced) — and so rain/snow don't wrongly cast shadows or darken AO.
    bool         castsShadow    = true;
    bool         contributesAO  = true;
    // A backdrop kilometres wide (LandscapeFarWater's blocks): drawn like any object, left out of the boxes that are fitted around
    // the scene (the sun shadow's, the GI probe grid's), which would otherwise spread over the whole world.
    bool         backdrop       = false;
    // Authored per-mesh opt-out (MeshComponent/SkeletalMeshComponent). False =
    // the object is lit as if nothing occluded it: every shadow source drops out
    // of its shading (cascades, the point/spot atlas, the ray-traced GI masks and
    // the cloud layer), which is what "fully lit" has to mean for a decorative or
    // self-lit prop. Reaches the shaders as an INVERTED per-object lane so every
    // fill site that zero-inits its uniforms keeps shadowing — see the backends.
    bool         receivesShadow = true;
    // Per-entity node-graph param override: empty = use the material's own
    // shaderParamData; otherwise the FULL merged HeParams block (16 vec4 = 64
    // floats) the backend uploads instead. Filled by the extractor from
    // MaterialComponent::paramOverrides; only set when the entity has overrides.
    std::vector<float> paramOverride;
    // Landscape layer weightmap for THIS object (terrain chunks only): the
    // painted per-texel layer weights of the chunk's parent landscape, bound so
    // a Landscape Layer Blend node can sample them. Null = not a landscape
    // chunk; the backend then binds the 1x1 layer-0 default so the node still
    // resolves. Per-OBJECT, not per-material: two landscapes can share one
    // material and still paint independently.
    HE::UUID     weightmapTextureId;
    // Mean of that weightmap over the whole landscape. The rasterizer samples the
    // real texel and never needs
    // this; a consumer that shades per INSTANCE with no texel at all (the DDGI
    // probe bounce) blends the material's per-layer colours by this mean instead
    // of reflecting one arbitrary layer. { 1, 0, 0, 0 } (= layer 0, the shader's
    // unpainted default) for everything that is not a landscape chunk.
    glm::vec4    landscapeLayerWeights = { 1.0f, 0.0f, 0.0f, 0.0f };
    // Index into RenderWorld::landscapes, or -1. Set on terrain chunks only: it
    // is what lets the GI REFLECTION kernels reconstruct the hit's UV and sample
    // the paint per texel, instead of settling for the mean above (a mirrored
    // hillside would otherwise be one flat colour). See GiLandscape.h.
    int32_t      landscapeIndex = -1;
    // Foliage cluster. -1 = an ordinary object, one entity = one entry. >= 0 = this
    // ONE object stands for a whole run of instances (one bucket of a foliage layer):
    // the index into RenderWorld::instanceBlocks that holds their storage, range and
    // parent matrix. Then `transform` is the FIRST instance's world matrix — a reader
    // that has never heard of clusters (a pick, a preview loop) still sees one real
    // plant, not garbage — and `worldBounds` is the box of the WHOLE run, or invalid
    // when the extractor could not read the mesh's own bounds yet (never culled, the
    // same fail-safe an ordinary object has). Only GeometryPass and
    // RenderSorter::batchDepthRuns unfold a cluster into its instances; culling,
    // sorting and material resolve all run over clusters, which is the point.
    int32_t      instanceBlock = -1;
    // Index into RenderWorld::shadowCasters, or -1 = the object casts its shadow as its own mesh, solid.
    int32_t      shadowCaster  = -1;
    // The same list: the drawn mesh and the holes in it, for the camera's pre-passes (GI, SSAO, reflections, decal
    // depth). Not shadowCaster: an object without a shadow has holes too, and a stand-in is another mesh. -1 = solid.
    int32_t      prepassCaster = -1;

    bool isCluster() const { return instanceBlock >= 0; }

    // The backends' per-pass "refine": replace the extractor's seeded bounds with
    // the real mesh bounds under this object's transform (the extractor leaves them
    // invalid for a mesh it could not read, and a unit-cube proxy for billboards).
    // EVERY backend refreshes bounds through this and nowhere else. A cluster keeps
    // what the extractor gave it: its box covers every instance of the run while its
    // `transform` is one instance, so refining would shrink the box to a single plant
    // and the whole bucket would vanish with it. tests/test_foliage_cluster.cpp reads
    // the backend sources and fails on a hand-written refine, so a sixth backend
    // cannot reintroduce the trap.
    void refineWorldBounds(const HE::AABB& meshLocalBounds)
    {
        if (isCluster() || !meshLocalBounds.isValid()) return;
        worldBounds = meshLocalBounds.transformed(transform);
    }
};

// Skinned renderable: same as RenderObject but carries bone matrices for GPU skinning.
struct SkinnedRenderObject : RenderObject {
    std::vector<glm::mat4> boneMatrices;
};
