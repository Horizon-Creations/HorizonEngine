# GPU-driven rendering, step 13: visibility buffer (2026-12-13)

Spec: Hive topic 384, step 13. Stage A (hardware raster of an ID, then one resolve per material) is done on Metal and
measured on the M5. Switch: `HE_GPU_CULL=1 HE_CLUSTER_LOD=1 HE_VISBUFFER=1` (off by default). Without
`HE_VISBUFFER` everything is step 12, byte for byte.

## What it is (Metal, stage A)

* `EncodeVisibility` (`MetalRenderer.mm`, on the G-buffer pass's command buffer, after the camera cull): every camera
  cluster slot that is "on" rasterises into an R32Uint ID, `((listEntry << 7) | tri) + 1`, plus the scene depth, which
  the G-buffer pass then loads instead of clearing. Same jittered raster matrix as the pass, so TAA sees one picture.
* `visClassify` (compute, 16x16 tiles) lists each slot's tiles and writes its indirect draw args (6 vertices a tile).
* `EncodeGBuffer` runs its draw loop twice: phase 1 draws only the resolves of the "on" slots (depth test always, no
  write), phase 2 draws everything else and skips the slots phase 1 resolved (`m_vis.drawn`).
* Built-in material: `gbufferVisResolve` (kUnlitMSL) refetches the triangle, computes perspective barycentrics
  (`heBary`) and runs gbufferMain's body in the same per-triangle quad loop as graph materials (next point). Analytic
  gradients (`gradient2d`) were 15 px off: the quad's finite differences are not the exact forward ones.
* Graph material: `MaterialShaderLibrary::visibilitySource` rewrites its G-buffer fragment. The six varyings become
  globals, `main` becomes `heMatMain`, a new `main` runs it once per distinct triangle of the 2x2 quad (IDs broadcast
  in one order, so the loop is quad-uniform), every lane evaluating that triangle's plane at its own pixel and the
  owner keeping the outputs. The implicit derivatives are then exactly the rasteriser's, also where the UV gradient
  jumps between triangles (the first version, one run with each lane on its own triangle, was 5201 px off).
  Pins: ID texture 32, arena buffers 21..26; vertex stage `kVisTileVertexMSL`.
* A slot is "on" when its material is built-in, or when the graph material's plain, instanced, cluster and resolve
  pipelines are all built (they build off the frame; until then the slot draws as in step 12). If phase 1 ever resolves
  fewer slots than are in the ID, a warning says so once (it would be depth without G-buffer).
* Witnesses: `CLUSTERTEST=...,tex` (512² checker, 4-texel cells, real mip chain: the mip a read takes shows as colour)
  and `,tex,graph` (the same checker through a graph material).

## Verified (M5, 1280x720, `DAYNIGHT=0 TOD=0.45 COVERAGE=0 GI=0`, pixels not within 1 px of step 12)

| Witness | AA off | TAA |
|---|---|---|
| `grid,tex` (built-in) | 0 | 0 |
| `grid,tex,graph` | 0 | 0 |
| `grid,graph` (FBM) | 0 | |
| `,sections` `,override` `,point` `,wall` | 0 each | |
| `GBUFFER=1`: `grid,tex` / `grid,tex,graph` | 0 / 0 | |
| `grid,tex` with SSAO / SSR / decal / GI on (80 frames) | 0 each | |

Early frames (`grid,graph`, FRAMES=3 and 5) match step 12 with the gating above. GPU time, median of 60 frames
(`GPUTIME`), step 12 → step 13: tex 7.84-8.32 → 7.27 ms, graph 7.55 → 7.33 ms, tex,graph 7.55 → 7.22 ms. `GPUPASSES`
GBuffer (its command buffer holds the cull, the ID pass and the classify as well): tex 3.04 → 1.74, graph 2.06 → 1.67 ms.
Test: `test_material_graph.cpp` "Visibility resolve variant" (rewrite + Metal cross-compile); the whole file passes.

## Stage B (Metal, Apple9): software raster of small clusters

Switch `HE_VISBUFFER_SW=1` on top of stage A. `kVisSoftMSL` is its own library, built only with 64-bit buffer atomics.
`heVisSoft` (in `HE_VIS_SOFT_MSL`, asked by both `vertexVisCluster` and the kernel) sends a cluster whose culling
sphere is under 16 px across and more than a metre away to software. `visSoftArgs` turns each slot's selected count
into threadgroups, `visSoftRaster` rasterises one triangle per thread into a W x H x 8-byte buffer
(`atomic_max` of depth << 32 | ID; pixel centres, 8 sub-pixel bits, top-left rule), and `visMerge` writes it into the
ID pass's targets with the depth test. Classify and resolve are unchanged.

Correctness: everything in software (threshold 100000) is 1 px off the hardware on `grid,tex`, so the coverage rule
holds; at 16 px `grid,tex`, `grid,tex,graph` and `,sections` (TAA too) are 0 px against stage A.

Measured against stage A (`grid,tex`, 12122 clusters, 1.41 M triangles selected, 1280x720):

| Software below | GPU ms (60 frames) | GPUPASSES GBuffer |
|---|---|---|
| stage A | 7.20 | 1.74 |
| 8 px | 7.32 | 1.84 |
| 16 px | 7.35 | 1.85 |
| 32 px | 7.43 | 1.96 |
| all | 10.05 | 5.11 |

No size wins on the M5: the LOD cut keeps the hardware's triangles near a pixel, and the fixed cost (clearing 7 MB,
the merge) is not paid back. It stays off by default. The first version dispatched one threadgroup per list capacity
entry (963 200 for 12 122 used) and cost +1.4 ms; the per-slot indirect dispatch removed that.

## Not verified / shortcuts

* Where the cut leaves one-pixel triangles, the quad loop runs a material up to four times a pixel. That is the
  hardware's own quad overshading in step 12, so no loss, but no gain either for an expensive graph (water).
* A build without shaderc has no visibility buffer (`EncodeVisibility` returns false).
* Resolve variants are never baked: a packaged game cross-compiles them at runtime (shortcut comment in
  `GetOrBuildMaterialPipeline`). Bake once `HE_VISBUFFER` becomes the default.
* Tiles buffer is slots x all tiles (shortcut comment in `EncodeVisibility`), fine for the witness counts.
* Only camera cluster slots (opaque, no WPO, not Masked: the step 12 cut already excludes the rest).
* A moving cluster instance's velocity, and the ID pass under very many slots: not measured.

## Handoff

Metal stage A done (c229793fc, 37fca5cf3, 452affd4f on `claude/project-thread-m36wtj`). Next, in order:
1. Stage B is built and measured (above, no win on the M5); a denser scene (foliage clusters, far terrain) is where it
   could pay; re-measure there before making it default.
2. Vulkan stage A (MoltenVK: no 64-bit atomics, so stage B stays a Metal-only path there; record the gap).
3. GL 4.1 keeps the classic G-buffer (no compute raster, no subgroup quads); check it still runs with the env set.
4. PC gaps into Hive step 20: D3D11/12 and GL 4.5 have no visibility path.
