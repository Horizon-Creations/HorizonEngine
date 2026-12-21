# gpu-driven step 24: D3D12 cluster LOD, view modes and streaming (2026-12-21)

Hive topic 384, step 24. D3D12 draws the cluster cut (steps 12/16/18) on the camera and on every shadow view, streams the
pages of a packed mesh, and has the Clusters / Cluster LOD view modes. **Skinned clusters (the third part of the step's
title) are not done**, see "Skinned" below. Witnessed on the RTX 4070 of NN-WS03, Vulkan as the reference on the same card.

## What is where (all in `D3D12Renderer.cpp`, `HE::ClusterTables::layoutRows` in `ClusterArena.cpp`)

* `kClusterSelectHLSL12` (l. 1169, cs_5_0, validator entry in `scripts/validate_embedded_shaders.py`): Vulkan's
  `cluster_select.comp` ported, one workgroup per (view, instance), two passes (count, then copy the triangles into the
  section's run of the pool). The arena's indices are the pool's head, the frame's runs start at `dynBase`; per-triangle
  cluster ids (`poolClu`) are written only while a view mode is on. Page feedback (used/wanted bits) goes through `stat`.
* `layoutRows` (new, shared): the rows/slots/works layout both backends build from `ClusterTables`; Vulkan's
  `buildClusterTables` now calls it (its cut-vs-off numbers are unchanged against step 20).
* Draws reuse step 23: one 32-byte record per row (`k_cullRecord`), root SRV per record, `ExecuteIndirect`
  ({SRV, DRAW_INDEXED}); cluster buckets carry bit 31 in the list so `kInstCullHLSL12` skips them;
  `countVisibleBucketed(.., clusterSlotBase)` keeps `HE_GPU_CULL_VERIFY` honest. Hooks: `drawCullView`/`drawCullBucket`
  (~12616), `planCameraGpu` (l. 12769; the camera select runs for 2 views when SSAO has its pre-pass: stat "2 views"),
  `planShadowGpu` (l. 12697; cascades by their texels, local cube faces), `runClusters` (l. 13022), `streamClusters`
  (l. 13000, scope `D3D12::ClusterStream`, `ClusterArena::tick` + `pageReader` = `detachedMountedEntryReader`, l. 13040),
  `HE::clusterLodActive()` (l. 15914), shadow-cache marking of meshes whose pages changed (`m_cluChanged`, l. 16376).
* View modes: `kClusterDebugHLSL12` (l. 1334) + `drawClusterDebug` (l. 13176), hooked after the landscape block.
* Witness tools: `docs/perf-audit/raw-gpu-driven-step24/clu.py` (editor dump, `HE_AB_NODEBUG=1` drops the debug layer),
  `tests/test_bench_export_reach.cpp` "bench: generate a cluster sphere project" (`HE_GEN_CLUSTER_PROJECT=<dir>`: four
  147k-triangle bumpy spheres with DAGs at 6/12/24/48 m, for the streaming witness).

## Three D3D12 facts the view modes ran into (each cost a run)

1. A root-descriptor buffer has **no bounds check**, and fxc runs the loads of a plain `if` for every vertex: the
   `(at - dynBase)` load wrapped for the arena's head and hung the GPU (`DEVICE_HUNG`, bisected to the shader). `[branch]`.
2. `SV_VertexID` counts from 0 in a draw: **`StartVertexLocation` is not in it** (Vulkan's `gl_VertexIndex` has it). The
   debug draw therefore goes one record at a time (`row` as a root constant, like Vulkan's one draw per row) and the
   vertex shader reads the record's first index from the command buffer (state `INDIRECT_ARGUMENT | NON_PIXEL_SHADER_RESOURCE`
   while a view is on).
3. A command signature must **end with its one Draw**: a trailing constant argument fails `CreateCommandSignature` and the
   view silently falls back to Lit (both modes then render the same picture, which is how it showed).

The debug pipeline takes Vulkan's depth bias (4, slope 1): the scene's vertex shader rounds the depth differently.

## Witness 1: the cut and the view modes (editor dump, HE_DUMP_CLUSTERTEST=6, same scene, dump.bmp at a fixed frame)

px > 2 / > 8 / > 32 and the largest difference (`ppmdiff.py`):

| compare | px>2 | px>8 | px>32 | max |
|---|---|---|---|---|
| D3D12 run vs run (4 runs) / Vulkan run vs run | 0 | 0 | 0 | 0 |
| D3D12 cut vs off | 1255 | 137 | 39 | 132 |
| Vulkan cut vs off | 1167 | 134 | 37 | 137 |
| D3D12 vs Vulkan, cut / off (the old cross-backend gap) | 21101 / 21036 | 358 / 368 | 0 / 0 | 24 |
| Clusters view, D3D12 vs Vulkan | 32051 | 1825 | 155 | 50 |
| Cluster LOD view, D3D12 vs Vulkan | 25285 | 1693 | 160 | 53 |
| Clusters view D3D12 run vs run | 0 | 0 | 0 | 0 |

The view-mode pictures show the same hash colours and the same level colours on both (side by side, attached to the topic as
`cmp_vm7.png`). Debug layer:
469 lines on D3D12 with the cut on, 10 with it off. **Not a regression**: the Logger collapses repeated lines
("previous message repeated N more times"), and `HE_CLUSTER_STATS` lines in between un-collapse the one warning
D3D12 already logged every frame (the SSAO position target is created with a white clear value and cleared black).
Summing the collapsed counts of the off run gives the same 460.

## Witness 2: shadows (point light at night, `HE_DUMP_CLUSTERTEST=6,point`, `HE_SKY_TIME=0`)

Shadow selection: 497 triangles on both backends, 110406 (sun cascades) in the lit run. `HE_GPU_CULL_VERIFY=1`: 88
GPU-vs-CPU comparisons over 8 frames, camera 2 views + 3 cascades + 6 cube faces, **0 mismatches**.

| compare | px>2 | px>8 | px>32 | max |
|---|---|---|---|---|
| D3D12 cut vs off | 12477 | 2925 | 25 | 82 |
| Vulkan cut vs off | 12437 | 2900 | 28 | 78 |
| D3D12 vs Vulkan, cut / off | 33871 / 33826 | 12734 / 12718 | 1488 / 1476 | 120 |

The cross-backend gap is the same with the cut off, so it is not the cluster path's (not investigated further).

## Witness 3: streaming game (exported `ClusterSpheres`, D3D12, 1280x720 windowed hidden, `HE_CLUSTER_LOD=1 HE_GPU_CULL=1`)

Export through `test_bench_export_reach` (`HE_REACH_ONLYREACHED=1 HE_REACH_NOBAKE=1`; `HE_PACK_CLUSTER_WHOLE=1` = whole).
Pak 30.61 MB paged (173 entries) / 30.60 MB whole (79). 400 profiled frames from frame 1, no errors in either log:

| | paged | whole |
|---|---|---|
| peak working set (profiled / unprofiled run) | 710.7 / 624.4 and 625.0 MB | 760.1 / 677.0 MB |
| pages resident / read from the pak | 47 of 98 / 43 | 98 of 98 / 0 |
| CPU pools | 20 MB | 45 MB |
| `D3D12::ClusterStream` median / p99 / worst | 0.002 / 0.25 / **3.35 ms** | 0.002 / 0.008 / 0.04 ms |
| `D3D12::ClusterTables` worst | 6.96 ms | 66.8 ms |
| `D3D12::ClusterSelect` worst (first frames) | 21.1 ms | 89.3 ms |
| median frame / GPU | 3.69 / 3.22 ms | 3.93 / 3.72 ms |

Frame 300 paged vs whole: 186 px > 2, 51 > 8, 5 > 32 (max 42); paged against a second paged run: 67741 > 2, 0 > 32 (the
animated sky is the noise). **Memory below whole: met** (-49 MB of the process, -56 % of the pools). **Main thread < 1 ms:
met in steady state, NOT in three frames**: frames 9, 12 and 13 (the first residency) take 1.9, 3.3 and 2.7 ms in `tick`.
Cause: `ClusterArena::alloc` grows the pools by `max(count, have/2, 4 MB)` through `vector::resize` (a reallocation with
a full copy) and the backend then uploads the pool whole (the 17-21 ms `ClusterSelect` frames). It is shared with Metal/Vulkan
(step 16 measured 0.53 ms worst there) and was left alone; a reserve sized from the DAGs' page bytes at stream start would
remove it. The peak working set is dominated by the D3D12/Streamline/DLSS runtime (~600 MB), the cut shows as the difference.

## Skinned (stage 5): not done

Footprint on D3D12 is small, which makes it a clean next step: the skinned pass is the only draw of skinned meshes in the
scene (`DrawScene`, `p.skinVelDraws.clear()` l. ~17563 .. `for (sdc : cmds.skinnedDrawCalls())` l. ~17588, root signature
`skinnedRootSig`, bones ring `k_maxSkinnedDraws` 256) plus the TAA velocity pass (l. ~17822); `skinnedDrawCalls()` is read
nowhere else in the file (grep), so I found no skinned draw in the shadow passes. Plan, from Vulkan step 14: `ClusterArena::ensureSkinned` (indices are the mesh's own vertex indices, so the cut
is the classic draw with another index source), a skinned arena/site apart from the static one with one bucket per object and a
per-frame GPU-scene-shaped instance table (transform, pose box), `runClusters` generalised to take that instance buffer and the
arena, then `ExecuteIndirect` of {DRAW_INDEXED} alone at `record offset + 8` (the record's draw args) per skinned draw instead of
`DrawIndexedInstanced`, in the colour pass and in the velocity pass. Witness: the editor's skinned dense scene (step 14).

## Limits

Sections of more than `kClusterMaxSections`, graph-material meshes, blended/vertex-offset materials and TAA/GI/SSR frames that
need whole LOD0 draw whole (as on Vulkan). No Hi-Z occlusion and no visibility buffer on D3D12. The view modes draw one
`ExecuteIndirect` per row (editor only). Not run: D3D11 (no cluster path), AMD iGPU, a pack with many more pages.

## Handoff

- **Topic / step:** 384, step 24 (D3D12 clusters). Branch claude/project-thread-m36wtj, commits 435a51656 (stage 1),
  5f45bc3cb (stage 2), then the doc + generator commit.
- **Done:** a) Clusters / Cluster LOD views on D3D12, pictures equal Vulkan's (px>32 155/160). b) paged game: 47/98 pages,
  pools 20 vs 45 MB, process peak -49 MB; ClusterStream median 0.002 ms. c) cut A/B vs Vulkan (witness 1), shadows (witness 2).
- **Not done / unmet:** skinned clusters; ClusterStream worst 3.35 ms (3 frames of first residency, >1 ms target).
- **Verified by:** he_tests cluster_build/gpu_cull_buckets/gpu_scene/foliage_cluster/hpak 123 cases green; shader validator
  71 HLSL / 74 GLSL compiled; the witnesses above, all headless on D3D12 + Vulkan (4070).
- **Not verified:** GPU time of the D3D12 cluster path (not measured; frame medians above are CPU-bound 3-4 ms scenes),
  AMD, a pack with many pages, eviction under a small budget in the game.
- **Decisions:** `layoutRows` shared with Vulkan; view-mode draws per row (SV_VertexID); shared `ClusterArena` growth left alone.
- **Traps:** compare `dump.bmp`, never logged triangle counts (the perf capture's camera flies); the Logger collapses repeated
  debug-layer lines; root SRVs have no bounds check (`[branch]`); `HorizonGame` does not re-copy `HorizonEngine.dll` into
  `deploy/Game` after a DLL-only build (copy `engine_bundle/HorizonEngine.dll` yourself); `powershell -File x.ps1 -A "a","b"`
  passes ONE string; he_tests / Python need the real APPDATA or numpy/PIL vanish.
- **Next steps:** 1. skinned clusters (plan above). 2. reserve the arena pools at stream start (removes the 3 spikes on all
  backends). 3. measure the cut's GPU time on a heavier scene (`HE_PROFILE_DETAILED`).
