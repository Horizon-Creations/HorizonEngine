# gpu-driven step 24: D3D12 cluster LOD, view modes and streaming (2026-12-21)

Hive topic 384, step 24. D3D12 draws the cluster cut (steps 12/16/18) on the camera and on every shadow view, streams the
pages of a packed mesh, has the Clusters / Cluster LOD view modes, and draws the cut of skinned meshes (step 14) in the
skinned colour and velocity pass. Witnessed on the RTX 4070 of NN-WS03, Vulkan as the reference on the same card.
The first run of this step stopped after stages 1-3 (static cut, view modes, streaming) with skinned undone and the
streaming spike open; the second run (this doc's "Skinned" and "Pool reserve" sections) finished skinned and measured the spike.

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
* Skinned (second run): `runClusters` is split into the site's table build and `dispatchClusters12` (l. 13073: arena, instance
  table VA and views are parameters; `syncClusterArena(cl, ClusterArena12&)`, `readClusterStat(S, what)`), `SkinClu12` /
  `planSkinClusters` (l. 13198 / 13226, called in `DrawScene` right after the static camera plan, l. 16060), `skinObjectOf`
  (l. 13278), `drawSkinCut` (l. 13290), the skinned colour loop (`skinCursor`, l. 17705) and the velocity pass (`SkinVelDraw::cutObj`).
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
(step 16 measured 0.53 ms worst there). **Superseded by "Pool reserve" below**: the 3.35 ms worst frame also contained the
`HE_CLUSTER_STREAM_LOG` line (every 60 frames, inside the scope), and a pool reserve brings the worst to 0.9-1.4 ms.
The peak working set is dominated by the D3D12/Streamline/DLSS runtime (~600 MB), the cut shows as the difference.

## Skinned (stage 5)

The skinned pass is the only draw of skinned meshes on D3D12 (colour pass, `skinnedRootSig`, bones ring `k_maxSkinnedDraws` 256,
plus the TAA velocity pass); `skinnedDrawCalls()` is read nowhere else, so there is no skinned shadow caster to cut. Vulkan's
idea (step 14) carries over unchanged: `ClusterArena::ensureSkinned` writes the DAG's indices as the mesh's own vertex indices, so
a cut is the classic skinned draw with another index source.

* `SkinClu12`: its own `ClusterArena12` (records only, `syncClusterArena` skips the empty vertex pool) and `ClusterSite12`; one
  bucket per skinned object (identity `bucketOf`), tables rebuilt when the objects' DAG pointers change (FNV key), one select over
  the camera view per frame. The `HE::GpuInstance` table (transform rows only) goes into the frame's staging memory and is bound
  as the select's root SRV: no persistent buffer, no per-frame vector.
* Draw: `drawSkinCut` binds the site's pool as the index buffer and runs one `ExecuteIndirect` of the select's records read as
  `DrawIndexed` alone (`DRAW_INDEXED`, stride 32, root signature `nullptr`, the draw arguments at `record + 8`), one record per
  section of the object (`sectionIndex` picks a section's row, -1 all of them). The skinned pipeline, bones CB, per-object CB and
  the mesh's three vertex buffers stay exactly as the whole draw binds them. The velocity pass draws the same rows (`cutObj`), so
  the two depths agree.
* Draw call -> object: the calls follow `skinnedObjects` in order (GeometryPass), so `skinObjectOf` walks a cursor matching
  (entity, mesh, transform); no match = that draw stays whole (safe).
* Falls back to the whole draw for: a DAG of another vertex count than the drawn mesh, more than `kClusterMaxSections` sections,
  a pool too small this frame (the select's own source-run fallback), `HE_CLUSTER_LOD=0`, a failed signature (logged).
* A skeletal reimport clears the skinned arena (the invalidation loop next to the static one); `resetGpuScene` resets it.
* shortcut: no pose box (the vertex shader poses the mesh, the cluster spheres are unbounded), so a character selects its cut
  even off screen; add the box when skinned crowds matter.

### Witness 4: skinned dense column (editor dump, `HE_DUMP_SKINTEST=0.5 HE_DUMP_SKINDENSE=192 HE_DUMP_SKINFLOOR=1 HE_DUMP_GI=0`)

A bumpy tube of 98304 triangles bent 0.5 deg/frame (step 14's scene), D3D12 and Vulkan on the same card, `dump.bmp` at a fixed
frame (`docs/perf-audit/raw-gpu-driven-step24/skin.py`, `HE_AB_SCENE=none`: the floor and the box are the dump's own static
meshes; a world of skinned meshes alone draws nothing on D3D12, see Limits). px > 2 / > 8 / > 32 and the largest difference:

| compare | px>2 | px>8 | px>32 | max |
|---|---|---|---|---|
| D3D12 run vs run, cut / classic | 0 / 0 | 0 / 0 | 0 / 0 | 0 |
| D3D12 cut vs classic | 55 | 55 | 55 | 181 (edges) |
| Vulkan cut vs classic | 59 | 55 | 55 | 181 |
| D3D12 coarse control (`HE_CLUSTER_ERROR_PX=64`) vs classic | 1021 | 313 | 313 | 181 |
| Vulkan coarse control vs classic | 1078 | 313 | 313 | 181 |
| D3D12 vs Vulkan: cut / classic / coarse | 4025 / 4033 / 4007 | 557 / 552 / 552 | 0 / 0 / 0 | 20 |

Engagement: the select picks 3064 triangles of 98304 (93 with the coarse control) on **both** backends, and the coarse control
turns the bumpy silhouette into a smooth cone (side by side, attached to the topic as `cmp_skin.png`). The D3D12-vs-Vulkan gap is
the same with the cut off and with it coarse, so it is not the cluster path's (Vulkan draws the column into the shadow map,
D3D12 never did). TAA (`HE_DUMP_AA=3`, bend 2 deg/frame): cut vs classic 338 / 184 / 70 px (>2 / >8 / >32); the control without
the skinned velocity (`HE_TAA_SKINVEL=0`) against the cut is 1578 / 505 / 314, so the velocity pass draws the cut and matters.
Four columns (`HE_DUMP_SKINCOUNT=4`): one select, 4 instances, 10722 triangles, cut vs classic 50 px > 32. Debug layer: the one
`ClearRenderTargetView` clear-value warning D3D12 already logged (468 lines with the cut on only because the stats lines un-collapse it,
as in witness 1), no other message, no error. `D3D12::SkinClusters` CPU 0.05 ms (4 frames); GPU time of the skinned cut not measured.

## Pool reserve (the first-residency spike)

*The remaining worst frame below was fixed in step 32: `docs/gpu-driven-step32-cluster-stream-first-residency-2026-12-22.md`.*

The previous run explained the 1.9 / 3.3 / 2.7 ms `ClusterStream` frames by `ClusterArena::alloc`'s `vector::resize` reallocation;
a `ClusterArena::Grow` profiler scope around that resize showed it is the larger part, not all of it. `appendStreamed` now reserves
the pools' capacity to the size of all appended DAGs' pages (capped at the budget; capacity only, so paged-out pages are never
touched) and `alloc`'s growth policy is unchanged (a first version that also clamped the step to the reserve changed the small-budget
streaming tests, `test_cluster_build` caught it, and it was removed). Paged game, `HE_CLUSTER_STREAM_LOG` off (its every-60-frames log
line sits inside the scope: frame 301 showed 3.4 ms by itself), four runs of 400 frames:

| | before (reserve only in the first form, n=4) | after (n=4) |
|---|---|---|
| `ClusterStream` median | 0.0008 ms | 0.0008-0.0009 ms |
| `ClusterStream` worst | 1.45 / 1.76 / 1.93 / 2.16 ms | **0.93 / 1.34 / 1.37 / 1.42 ms** |
| `ClusterArena::Grow` worst (4 frames) | 0.73-1.36 ms | 0.69-0.93 ms |
| peak working set (profiled) paged / whole | 646-660 / - | 656-661 / 687-689 MB |

The original 2.9-3.4 ms worst frames (run 1 and the previous run) had the log line in them. What remains in the 3-4 first-residency
frames is the first touch of `resize`'s zero-fill (4 MB steps, 0.7-0.9 ms of page faults, not a copy any more) plus the page decode of
the 1 MB per tick; so **main thread < 1 ms: met in median and p99 (0.2-0.4 ms), not reliably in the worst frame (0.93-1.42 ms)**. Memory
stays below whole (-28 to -32 MB peak working set here, -49 MB in the first run; the whole run varies 688-760 MB with the machine's
state). The GPU side of those frames (whole upload after a pool growth, `ClusterSelect` 13-21 ms) is untouched: it follows
`dirty = true` on growth, in all three backends.

## Limits

Sections of more than `kClusterMaxSections`, graph-material meshes, blended/vertex-offset materials and TAA/GI/SSR frames that
need whole LOD0 draw whole (as on Vulkan). No Hi-Z occlusion and no visibility buffer on D3D12. The view modes draw one
`ExecuteIndirect` per row (editor only). Not run: D3D11 (no cluster path), AMD iGPU, a pack with many more pages.
Skinned: no pose box (a character selects its cut off screen too), no skinned shadow caster on D3D12 (it never drew one), a DAG
whose vertex count differs from the drawn mesh or more than 16 sections draw whole, the Clusters / Cluster LOD view modes do not
show skinned clusters. A world of skinned meshes alone draws nothing on D3D12 (`DrawScene` early return, older than this step,
not touched). A pool growth still sets `dirty` and re-uploads the whole pool (shared with Metal/Vulkan).

## Handoff

- **Topic / step:** 384, step 24 of the GPU-driven rendering topic (D3D12 clusters, second run).
- **Branch / commit:** claude/project-thread-m36wtj, stages 1-2 435a51656 / 5f45bc3cb, reserve d1e9f2086 + 7e11c2f93, skinned
  6bc388237, then the reserve test + this doc (pushed: see the result post).
- **Why the first run was open:** it stopped after the static cut, the view modes and streaming; skinned was only a plan and the
  worst `ClusterStream` frame (3.35 ms) was explained by the pool growth alone, but the `HE_CLUSTER_STREAM_LOG` line sat in the
  scope too. No code was missing for the three done parts, so nothing was redone; skinned + the spike are this run.
- **Done:** a) Clusters / Cluster LOD views, pictures equal Vulkan's. b) paged game: 47/98 pages, pools 20 vs 45 MB, peak working
  set -28...-49 MB vs whole, `ClusterStream` median 0.0008 ms. c) cut A/B vs Vulkan (witnesses 1, 2, 4): same selected triangles
  (3064 / 93), same 55 / 313 edge pixels, TAA velocity draws the cut. d) skinned DAG cut in the skinned colour + velocity pass.
- **Unmet, named:** "main thread < 1 ms" holds in median and p99 but NOT for the worst frame: 0.93-1.42 ms in the 3-4 frames of
  first residency (zero-fill first touch of the 4 MB growth steps + 1 MB/tick page decode). It was 1.9-3.4 ms before.
- **Files:** `D3D12Renderer.cpp` l. 13073 `dispatchClusters12`, 13198 `SkinClu12`, 13226 `planSkinClusters`, 13278 `skinObjectOf`,
  13290 `drawSkinCut`, call 16060, colour loop 17705; `ClusterArena.cpp` `appendStreamed` (reserve) + `alloc` (Grow scope);
  `tests/test_cluster_build.cpp` "appending a streamed DAG reserves ...".
- **Verified:** he_tests cluster_build 15 cases (690 assertions), gpu_cull_buckets, gpu_scene, foliage_cluster, hpak: 124 cases green
  (scratch APPDATA); witnesses 1-4 above on D3D12 + Vulkan (RTX 4070), debug layer clean apart from the old clear-value warning.
- **Not verified:** the whole `he_tests` run (it hangs in an EngineContent test that needs ctest's isolated HOME, so the full suite
  was not run; CI will); GPU time of the cut (CPU `SkinClusters` 0.05 ms only); skinned frame-time A/B; AMD; D3D11; a pack with
  many pages; eviction in the game; the new reserve test was not run against the code without the reserve.
- **Decisions taken:** skinned has its own arena/site, one bucket per object, no pose box; draw-only signature at `record + 8`;
  pools reserved (capacity only), growth policy and `dirty` untouched (a step clamp broke two small-budget tests, removed).
- **Pending:** the skinned-only-world early return in `DrawScene`; the whole re-upload after a pool growth (all backends); pose
  box for crowds; GPU time on a heavier scene (`HE_PROFILE_DETAILED`).
- **Traps:** compare `dump.bmp`, never logged triangle counts; `HE_CLUSTER_STREAM_LOG` puts a log line inside the `ClusterStream`
  scope (measure with it empty); skinned witness = `HE_AB_SCENE=none HE_DUMP_SKINFLOOR=1` (a skinned-only world draws nothing);
  the Logger collapses repeated debug-layer lines; root SRVs have no bounds check; `HorizonGame` does not re-copy
  `HorizonEngine.dll` after a DLL-only build (copy `engine_bundle/HorizonEngine.dll`); he_tests/Python need the right APPDATA.
- **Next steps:** 1. fix the skinned-only-world early return, then re-run witness 4 without the floor. 2. avoid the whole upload
  on pool growth (`dirty`) in `ClusterArena` for all backends. 3. pose box + GPU time of the skinned cut.
