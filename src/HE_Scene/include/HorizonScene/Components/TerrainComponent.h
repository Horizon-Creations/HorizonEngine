#pragma once
#include <Types/UUID.h>
#include "HorizonScene/WaterField.h"
#include <cstdint>
#include <vector>

// Paintable landscape layers: three RGBA8 weightmap pages of four channels each.
// Must equal HE::kMatMaxLandscapeLayers (MaterialGraph.h) — test_terrain pins it.
// The largest resolution a landscape can have: 1025 = 2^10 + 1, the top of the 2ⁿ+1
// ladder every landscape is snapped to (TerrainSculpt::ensureHeights).
// The clamp used to be 1024, which is NOT on that ladder: a landscape of 513..1024
// snaps UP to 1025, every consumer clamped it back down to 1024, and the height
// field (1025² samples) never matched the grid it was read as (1024²) — so it was
// read as flat.
inline constexpr uint32_t kTerrainMaxResolution = 1025;
inline constexpr int kTerrainWeightPages = 3;
inline constexpr int kTerrainMaxLayers   = 4 * kTerrainWeightPages;

struct TerrainComponent {
    float    sizeX       = 100.0f;
    float    sizeZ       = 100.0f;
    uint32_t resolution  = 128;
    float    heightScale = 20.0f;
    int      seed        = 0;   // 0 = flat terrain; non-zero = fBm noise
    // The single landscape's distance-LOD aggressiveness (1 = default). Saved with it.
    float    lodDistanceScale = 1.0f;
    int      octaves     = 4;
    float    frequency   = 1.0f;
    float    lacunarity  = 2.0f;
    float    gain        = 0.5f;
    // Texture repeats across the WHOLE terrain. The generated UVs run 0..1 over
    // the full landscape, so at 1 a texture is stretched across every metre of
    // it — set this to the number of tiles you want (e.g. sizeX/4 for a 4 m
    // texture). 1 = the historical behaviour.
    float    uvTiling    = 1.0f;
    HE::UUID heightmapTexture{};  // Phase 2: greyscale heightmap source

    // ── Tessellation / displacement (serialised) ─────────────────────────────
    // The near-camera refinement the single landscape had (tessellationFactor ×
    // the grid plus the displacement map's detail). Saved with the component, so
    // an old scene loads and saves unchanged.
    int      tessellationFactor   = 1;      // 1 = off, 2 or 4
    float    tessellationDistance = 50.0f;  // camera → chunk centre, world units
    HE::UUID displacementTexture{};         // tileable greyscale detail; none = smooth only
    float    displacementStrength = 0.0f;   // black-to-white, world units; mid-grey = 0
    float    displacementTiling   = 0.0f;   // repeats across the terrain; 0 = follow uvTiling
    bool     dirty = true;        // the whole height field changed; not serialised
    // Per-vertex sculpted heights (size == res*res overrides fBm); serialised.
    std::vector<float> sculptHeights;

    // ── Material layers (paint) ──────────────────────────────────────────────
    // Per-texel layer weights, RGBA8 = layers 0..3 (R=0 … A=3), row-major over
    // the terrain's 0..1 UV range. The MATERIAL defines what the layers mean:
    // a Landscape Layer Blend node names them and the shader blends its inputs
    // by these weights (MaterialAsset::graphLayerNames). Empty = unpainted, the
    // shader then falls back to layer 0.
    //
    // Kept inline (base64 in the scene, like sculptHeights) rather than as a
    // separate texture asset: it is terrain data, not shared content, and this
    // way a landscape is one self-contained thing to copy or undo.
    uint32_t              weightRes = 512;   // weightmap side length in texels (256 made a round stamp a visible polygon)
    std::vector<uint8_t>  layerWeights;      // weightRes² × 4 bytes, or empty
    // Layers 4..7 (R=4 … A=7), same layout as layerWeights. Empty = all four
    // zero, which is every landscape painted before there were eight layers —
    // they load without it and render exactly as before. Allocated by the first
    // stroke on layer 4+, never without layerWeights; the weights of one texel
    // sum to 255 across ALL pages. Uploaded as the right half of a 2:1 weightmap
    // (the middle third of a 3:1 one) in the same texture (TerrainPaint::
    // buildWeightTexture), so the shader needs no second sampler or binding on
    // any backend.
    std::vector<uint8_t>  layerWeights2;
    // Layers 8..11 (R=8 … A=11), same layout again. Empty = all four zero, which
    // is every landscape painted before there were twelve layers: it saves and
    // uploads exactly as it did, and loads without the key. Allocated by the
    // first stroke on layer 8+, never without layerWeights2 beside it. Uploaded
    // as the right third of a 3:1 weightmap, and only once a byte in it is set.
    std::vector<uint8_t>  layerWeights3;

    // ── Mixed texture groups (Thema 233) ─────────────────────────────────────
    // A terrain's group is its landscape material (MaterialComponent::materialAssetId). With
    // groupMix on, up to all four groups show on the one terrain: weight layers 8..11 are no
    // paint layers then but the SHARE of group 0..3 (AutoLandscapeGroupId) of every texel,
    // summing to 255. They are kept out of the 255-sum of the paint layers (TerrainPaint),
    // and only the group brush writes them. Off (every landscape before this field, and the
    // default) the layers are plain paint layers again. Saved only once it is on.
    bool groupMix = false;
    // The group the terrain was (an AutoLandscapeGroupId) when the mix went on, -1 while it is off. With
    // the mix on the terrain's material is the mix material and no longer names its group; this does,
    // and it is the group the material returns to when the mix goes off.
    int  baseGroup = -1;

    // ── Water ────────────────────────────────────────────────────────────────
    // The water bodies on this landscape and the raster that says where they are
    // (WaterField.h). One model for the water brush and the lake tool. Saved with
    // the terrain, under the "terrain" block, only once there is something to save.
    // Its edits touch neither `dirty` nor `regionDirty`: a water edit is not a
    // ground edit (Field::dirty is the water surface's own flag).
    HE::water::Field water;

    // ── What the brushes touched (never serialised) ─────────────────────────
    bool     weightsDirty = false;   // the layer weights changed
    // The sculpt dirty-region in terrain-local XZ.
    bool     regionDirty = false;
    float    dirtyMinX = 0.0f, dirtyMinZ = 0.0f, dirtyMaxX = 0.0f, dirtyMaxZ = 0.0f;
};
