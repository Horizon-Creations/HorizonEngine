# GPU-driven rendering, step 12: cluster LOD at runtime (2026-12-13)

Spec: Hive topic 384, step 12 (analysis doc "Schritt 5", runtime half). Metal done and measured on the M5; Vulkan/MoltenVK
and GL 4.1 below. Switch: `HE_GPU_CULL=1 HE_CLUSTER_LOD=1` (off by default, like the rest of the GPU path).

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

## Handoff

Metal step 12 done (commits 55f9ed6e4 .. aa3cb0dbc on `claude/project-thread-m36wtj`). Next, in order:
1. Vulkan/MoltenVK: arena + `clusterSelectKernel` as GLSL compute (the MSL is the reference; fold the dispatch into two
   dimensions past 65535 groups), then every consumer of the camera buckets: ring 0 (forward and the deferred G-buffer,
   `drawDCVk`), 1 GI pre-pass, 2 SSAO/reflection pre-pass, 3 decal depth, 4 Hi-Z, and the shadow views. Check
   `HE_CLUSTER_STATS` counts against Metal's for the same witness, then the image A/B with `RHI=Vulkan`.
2. GL 4.1: no compute, cluster LOD stays off; check that LODSystem keeps the levels (flag never set) and images unchanged.
3. PC gaps (D3D11/12, GL 4.5): not built, record in Hive step 20.
