# GPU-driven rendering, step 12: cluster LOD at runtime (2026-12-13)

Spec: Hive topic 384, step 12 (analysis doc "Schritt 5", runtime half). Metal and Vulkan/MoltenVK done and measured on
the M5; GL 4.1 keeps the asset levels. Switch: `HE_GPU_CULL=1 HE_CLUSTER_LOD=1` (off by default, like the rest of the GPU path).

## What it is (Metal)

- **Arena** `ClusterGpu` (`MetalRenderer.h`): every resident mesh's CLOD pages decoded once into one vertex/index/record
  arena (`kClusterRecordBytes` = 80); rebuilt on mesh invalidation.
- **Selection** `clusterSelectKernel` (`HE_CLUSTER_MSL`): one dispatch over (view x instance of a cluster bucket). Each
  view culls the instance box and every cluster sphere with its own frustum and cuts with the camera's metric
  (`heClusterErr`, clusterlod.h's projected error, `HE_CLUSTER_ERROR_PX`, default 1 px). Output: one indirect draw per
  (view, slot), the list region of view v at `v*listTotal`. `SelectClusters` builds tables per mesh serial;
  `ClusterGpu::Sel` holds one 3-buffer ring per site (camera, shadow).
- **Who draws the selection**: G-buffer (built-in and graph materials without WPO, not Masked;
  `MaterialShaderLibrary::standardVertexCluster`), velocity, Hi-Z occluders (`vertexDepthCluster`), SSAO pre-pass
  (`ssaoPosVertexCluster`), GI shadows' G-buffer pre-pass (`giGBufVertexCluster`), cascades and point/spot layers
  (one select per frame over all shadow views, `HE_CLUSTER_SHADOW_PX`).
- **LOD rule** `LODSystem.cpp` `drawsClusters`: a mesh with a DAG whose every material qualifies stays at LOD0 (no asset
  levels), else keeps its levels. `HE::clusterLodActive` is set per frame by the renderer, only on the deferred path
  with the twins built, so the forward path keeps the levels.
- **Error bound** `ClusterBuild.cpp`: `simplify_error_merge_additive = 1` (see Verified). The CLOD chunk is version 3
  now (same layout): a v2 chunk carries the too-small errors and is dropped on load with a warning; rebuild those
  meshes with `asset_compiler --clusters`.

## Verified

- `test_cluster_build` new case: every simplified cluster of a smooth sphere lies within the error it is selected by.
  With clusterlod's default merge 172 of 174 were over it (up to 1.95x); additive merge: 0 over, worst 0.85.
- `test_auto_lod`: a DAG mesh keeps LOD0, a WPO or Masked material keeps the levels. `test_material_graph`,
  MaterialShaderLibrary cases, `test_foliage_cluster`, `test_gpu_scene`, `test_gpu_driven_caps` pass.
- Images (`HE_DUMP_CLUSTERTEST`, GI=0, `pixel_shift_metric.py`, "not within 1 px" against the whole mesh, 1280x720):
  grid coverage (GBUFFER=1) 326 -> **6 px** after the error fix (t=0.5: 1 px; of the 6, two are a sub-pixel silhouette
  of a far sphere, four a shading step one count over the tolerance on a near red band, the simplified normals); lit grid with cluster shadows
  387 -> 43 px; 6 spheres with sections/override 20 px; graph material 34 px; point light 19 px; wall witness 0 px
  with Hi-Z (camera cull 330 -> 62 instances). A coarse cut (64 px) visibly drops the levels: the path is live.
- Time, 400-sphere grid, the spheres carrying the editor's default AutoLod chain (`,autolod`, the fair baseline).
  GPU work (serialised per pass, `GPUPASSES=1`, the sum is the frame), GI on: **6.93 -> 3.83 ms** (G-buffer 3.85 -> 1.70,
  GIShadow 2.42 -> 1.22); GI off: 11.7 -> 4.3 ms. The plain `GPUTIME` span (10.9 -> 8.1 GI off, 6.66 -> 6.42 GI on)
  covers several command buffers and the CPU's encoding between them: this scene is CPU bound, `Render()` takes 8.0 ms
  in both modes (logged by `GPUTIME` now). Against meshes without levels: GI off 47.3 -> 8.1 ms.

## Not verified / shortcuts (in the code as `shortcut:`)

- WPO and Masked materials draw whole meshes with their asset levels (the cut knows no offset or cut-out).
- The reflection pre-pass on its own (the `!mrt` case, SSR without MRT) draws cluster buckets as whole LOD0 meshes.
- A failed cluster twin of a graph material leaves that bucket's G-buffer on the whole mesh while velocity, AO and Hi-Z
  draw its clusters (log only); the graph twin does not read the Hi-Z answer; cluster twins are never baked (a
  packaged game without the translator draws those buckets whole).
- Hi-Z cluster occluders have no screen-size filter. The GI ray-traced pass still uses whole-mesh BLAS.
- A material found only by path counts as built-in. No temporal crawl test (two camera positions) of cluster shadows.
- A texel-based shadow cut (cascade half texel) was tried: invisible only at 1/8 texel, where it saved 3 % of the shadow
  triangles; dropped.

## Vulkan / MoltenVK

- Shared: `HE::ClusterArena` / `ClusterTables` (`ClusterArena.h`). The arena also holds each section's source triangles
  as one run (`Mesh::lod0First/lod0Count`), the fallback below.
- MoltenVK has **no indirect count** (tier `Compute+Indirect`; Metal's tier is `Full`). The first port wrote one
  indexed-indirect draw per selected cluster and drew each slot with `drawCount = list capacity`: selection and image
  matched Metal, but MoltenVK expands multi-draw on the CPU: `Render()` 16 -> **306 ms**. Dropped.
- Shipped shape: `cluster_select.comp` (one workgroup per (view, instance)) counts each section's selected triangles in
  workgroup memory, takes one run of an index pool per section and copies the triangles in; per (view, section,
  instance) one indexed draw `{indices, 1, run, 0, fixed slot}`. A slot draws its row with one `vkCmdDrawIndexedIndirect`
  over the bucket's instances, the pass's own instanced pipeline, the arena as vertex buffer, the ring's `out` as
  instance buffer. `inst_cull.comp` writes a cluster instance's {mvp, model} at the fixed slot `(V + v) * instances + i`
  every frame, zero when culled (frustum or Hi-Z), so no pipeline needed a twin (graph materials included).
- Consumers: forward and deferred ring 0 (`drawGpuIndirect`), rings 1-4 (`drawCameraBuckets`: GI pre-pass, SSAO and the
  reflection pre-pass with or without MRT, decal depth, Hi-Z occluders), the shadow views, and velocity: a moved
  instance draws its own cut (`drawClusterInstance`), so it tests the depth the G-buffer wrote.
- Index pool per site and frame: head = the arena's indices, then the frame's runs. Its first size is the instances'
  full meshes, at most 4M indices; it grows to 1.25 x what a frame asked for. A frame that runs out draws those sections
  **whole** from their source run (never a hole) and logs it: the grid's first frame draws 98 shadow sections whole.

Measured (`RHI=Vulkan`, 400-sphere grid, 1280x720):
- `HE_CLUSTER_STATS` equal to Metal's: camera 1409728 triangles, shadow (3 views) 5808015.
- Coverage (GBUFFER=1, COVERAGE=0) 2 px not within 1 px; lit 60 px; forward path (`RENDERPATH=forward`) 60 px.
- Time with the editor's AutoLod chain on the spheres (`,autolod`, `GPUTIME=60`, the frame waits for the GPU here):
  GI off 16.5 -> **10.2 ms**, GI on 17.8 -> **11.3 ms** (measured on 916ec69ce; the first numbers came from the build
  with the pool-head bug, whose GI run had lost the spheres: GI on read 9.4 ms there).
- Cost of the copy: the pool holds 4.2M (camera) and 17.4M (shadow) indices for this scene; 2 frames in flight.

- Witness matrix, Vulkan LOD0 vs LOD1, "not within 1 px": `,sections` 0, `,override` 0, `,point` 33, `,wall` (Hi-Z)
  1, SSAO 60, SSR 61, decal 55, `,graph` 241 (Metal 69; the diff is FBM grain on the sphere surfaces), GI on 576 at 20 frames,
  29 at 80 frames. Not the cut: with both thresholds at 0.01 px it stays 516. Frame 1 shows why: the LOD0 run has no sun
  mask yet on the ground, the LOD1 run (a slower first frame) already traces one, and the GI history carries that start
  for a few dozen frames. Metal frame 1: 127 px. `HE_GPU_CULL_VERIFY` 0 mismatches (cluster instances leave the bucket counts).
- Bug found by that matrix: a regrown pool can get the old `VkBuffer` handle back, so the head copy keys on the size.
- Not verified: velocity of a moving cluster instance (`drawClusterInstance`; the dump moves nothing), the frame a
  pool runs out is seen only in the log (GI run: 6 camera, 817 shadow sections whole in the first two frames).

Vulkan shortcuts: a mesh of more than 16 sections draws whole (`kClusterMaxSections`); the pool never shrinks; GL 4.1:
`clusterLodActive` is never set, images with and without `HE_CLUSTER_LOD` are identical (0 px).

## Handoff

Metal step 12 done (commits 55f9ed6e4 .. aa3cb0dbc on `claude/project-thread-m36wtj`). Next, in order:
Vulkan/MoltenVK and the GL 4.1 check done as well (above). Next:
1. PC gaps (D3D11/12, GL 4.5): not built, record in Hive step 20. A PC Vulkan with indirect count could draw per
   cluster instead of copying indices; not built (one path, measured on the Mac only).
2. Step 13.
