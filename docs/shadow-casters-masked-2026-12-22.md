# Shadow stand-ins and masked shadows (D3D12)

> The other backends followed the same day: `docs/gi-rendering-gaps-2026-12-22.md`, section 8.

A shadow pass drew every caster as its own mesh and solid. A tree therefore cost all its leaves once per
cascade, and a tree card cast its whole rectangle. Both are now data on the object:

- `LODLevel::shadowMeshId` names the mesh that casts while that level is drawn (null = the level itself).
- Graph materials with blend mode Masked cut their holes in D3D12's shadow maps.

The extractor puts both into `RenderObject::shadowCaster`, an index into `RenderWorld::shadowCasters`
(mesh + parts, a part being solid or masked). `RenderSorter` groups shadow batches by that mesh and caster;
AO and GI keep the drawn mesh. A backend that cannot cut holes ignores a stand-in with Masked materials.

The mask is the material's G-buffer fragment cut off behind the generator's `discard`
(`MaterialShaderLibrary::maskedDepthFragment`), so no colour or lighting text runs in the shadow pass.

Measured in the exported medieval village (RTX 4070, 1920x1080, D3D12, GI off, median of 3 runs each):

| view | shadow pass before | after | frame before | after |
|---|---|---|---|---|
| forest edge | 32.1 ms | 4.2 ms | 53.3 ms | 24.7 ms |
| forest | 27.3 ms | 1.5 ms | 46.2 ms | 18.9 ms |
| start | 25.5 ms | 6.5 ms | 46.0 ms | 26.5 ms |

## Handoff

- **Topic / step:** shadow stand-ins and masked shadows, single step
- **Branch / commit:** `claude/masked-shadows-d3d12` @ fe4b9aa09 (pushed: yes)
- **Done:** simple meshes cast for detailed ones; Masked graph materials cast leafy shadows on D3D12.
- **Files touched:** `RenderExtractor.cpp` (`resolveShadowCasters`), `RenderSorter.cpp` (`sortByMesh`,
  `batchDepthRuns`), `RenderObject.h` (`ShadowCaster`), `MaterialShaderLibrary.cpp` (`maskedDepthFragment`),
  `D3D12Renderer.cpp` (`shadowMaterial`, `drawMaskedDepth`, `renderDepthLayer`), `SceneSerializer.cpp`,
  `SceneSystems.cpp` (`collectAssetRefs`: what an export packs and a game preloads), `LODComponent.h`
- **Verified:** see the table; three single trees with `HE_MASKED_SHADOWS=1/0` (leaves against rectangles);
  tests in `test_culling`, `test_rendergraph`, `test_auto_lod`, `test_material_graph` (WARP PSO)
- **Not verified:** local light shadow layers with masked casters, Metal, a material with animated vertices
- **Decisions taken:** the stand-in is set by hand per level, the Inspector only shows its id
- **Pending:** the D3D12 SSAO position prepass still draws cards solid;
  foliage layers and generated LOD chains have no stand-ins
- **Traps:** with GI on the sun shadow is ray traced and the shadow map is not visible, so judge with GI off.
  A stand-in that is not resident falls back to the drawn mesh without a word.
- **Next steps:** 1. the masked cards in D3D12's SSAO position prepass (`runSSAO`).
