# GPU-driven step 16: cluster streaming with GPU feedback (Metal, Vulkan)

Hive topic 384, step 16. The cluster LOD path (step 12, `HE_CLUSTER_LOD=1`) no longer needs every page of every DAG in
GPU memory: a budgeted pool holds the pages the camera draws from, the select kernel reports which pages it draws from
and which missing ones the full cut wants, and the arena loads and evicts by that. A missing page draws its coarser
parent in its place, never a hole.

## The cut over partly resident pages

`ClusterMesh::selectedResident` (`ClusterMesh.h`): a group whose page is missing reads as an error below every
threshold. Its own clusters never draw; the clusters simplified from it draw in its place. That is `selected()` on errors
changed by a monotonic map, so the cut stays crack-free as long as the resident set is closed toward the coarse side
(`closeResidency`, `coarserPages`: a resident page's groups' coarser groups are resident too).
Test: `test_cluster_build.cpp` "a cut over partly resident pages is closed and draws coarser instead of holes" (random
closed sets, 4 thresholds, `openEdges == 0`, no missing page drawn, never finer than the full cut; a non-closed set
shows a hole, so the closure is needed).

## The pool (`HorizonRendering/ClusterArena.*`)

* `ensure()` streams by default (`HE_CLUSTER_STREAM=0` = whole as before; `HE_CLUSTER_POOL_MB`, default 512, covers
  verts + indices). Every record stays resident. Record pad words: [17] `miss` (`kMissSelf` = own page missing,
  `kMissRefined` = the page it was simplified from is missing, it draws in its place), [18] its page id over all meshes.
* A mesh comes in whole while the pools are under half the budget (a scene that fits looks as without streaming),
  else with its root pages (groups never replaced, closed) and the rest on demand.
* `tick(used, wanted, words)` once a frame: releases ranges freed 4 ticks ago (frames in flight may still draw from them),
  marks used pages (and their needs) recent, loads up to 16 wanted pages with their closure, evicts the least recently
  used page that has no resident finer page needing it (not a root, unused for 8 ticks) when there is no room.
* Geometry changes go to `geoLog` (in place, ranges per version); records change as a whole fresh copy
  (`recordsDirty`: a frame in flight keeps the snapshot it selected with, so `own` and `dependents` never tear).
* Fallback run per section (`lod0First/lod0Count`, Vulkan's full index pool) is the root cut, which never leaves;
  `sourceIndices` keeps Vulkan's pool sizing on the source triangle count.
* `ensureSkinned`, `ensureOwnVertices` stay whole (`shortcut:` in the header).
* Test: "streamed pages under a small budget stay crack-free, evict and settle": two meshes, a budget for one whole and
  the other's coarse pages, the camera near one then the other six times, then a sweep. Each frame's cut from the pools is
  closed, never draws a missing page, closure holds, resident ranges never overlap, the pool stays in budget:
  106 loads, 91 evictions, settles within 20 frames.

## Backends

* **Metal** (`clusterSelectKernel`, `DispatchClusterSelect`, `StreamClusters`): the kernel computes the full cut and the
  resident one; the camera's select ORs `used`/`wanted` bits into a feedback ring of 4 shared buffers (state set in the
  command buffer's completed handler); the newest finished one feeds `tick`. Page vertices/indices are memcpy'd into
  `vb`/`ib` in place, records a fresh buffer. Shadow selects read residency but write no feedback (the camera decides what
  is resident; a shadow draws whatever is there, coarser at worst).
* **Vulkan** (`cluster_select.comp` binding 8 + push constant `fbWords`, `streamClusters`): feedback per frame slot,
  read when the slot comes round (its fence waited). `vb` ranges in place, each site's per-slot pool head takes the
  index ranges since its own `poolGeo` version.
* Meshes whose pages changed (`changedMeshes`) mark their objects' boxes in the shadow cache with `staticToo`.
* **GL 4.1** has no cluster path (none of step 12-15's cluster drawing exists there), so nothing to hook.

## Verified (A2 witness: Präsi + 25 `dead_tree_trunk_02_a`, 2 pages, `HE_CLUSTER_LOD=1 HE_GPU_CULL=1`, frame 450)

| Backend | stream off vs on (512 MB) | on, GPU p50 | 0.6 MB budget |
|---|---|---|---|
| Metal | 28 px > 2, 0 > 32 | 43.56 → 43.67 ms | root page only, 1 wanted, coarser trunks, no holes (`c18/s16a_off_tiny.png`) |
| Vulkan (MoltenVK) | 73 px > 2, 0 > 32 | 40.50 → 40.39 ms | the same (`c18/v16a_off_tiny.png`) |

**On-demand witness** (four bumped icospheres, 82k-328k triangles, 134 pages, 67.5 MB in all, placed 5-50 m from
the camera; `HE_PERF_CAM_FLY=0.08 HE_PERF_CAM_STOP=200`, frame 450 after the stop, against `HE_CLUSTER_STREAM=0`):

| Budget | Metal | Vulkan (MoltenVK) |
|---|---|---|
| 25 MB | 60 pages resident, 0 evictions, final frame 20 px > 2, 0 > 32 | - |
| 12 MB | 36 loads, 10 evictions, 59 starved during the fly, 0 wanted after the stop; final frame 311 px > 2, 0 > 32 | the same counts; 337 px > 2, 0 > 32; no "index pool full" |

Stream time per frame (12 MB, frames 100-500 of the run, which hold the second half of the fly and the stop):
`Metal::ClusterStream` 0.017 ms average, 1.14 ms worst; `Vk::ClusterStream` 0.017 ms average, 1.18 ms worst; both
under the 4 ms cap. Not verified on the GPU: holes in flight. The fly is time-based, so a mid-flight frame of the
streamed run and of the stream-off run are not at the same camera; the CPU test covers the cut in motion.

## Streamed cells: no placeholder cube (16f)

An entity whose mesh is still on its way (`ContentManager::isLoadPending`: a pak entry or a known file with an async
load pending) is left out of the frame by the extractor's filter (`RenderExtractor.cpp`, `extractMeshes`), asked only
while any load is in flight (`asyncInFlightCount`). The placeholder cube stays for a mesh that is not coming. A LOD row
is bound only once all its levels are resident (`LODSystem.cpp`), so a level switch never meets a missing mesh.

So that this does not turn the cube into a hole, an HLOD proxy stays until the built cell's assets have arrived:
`CellRuntime::cellDrawReady(x, z)` (the refs each slice asked for, dropped as `ICellHost::cellAssetPending` says they
arrived), passed to `LandscapeHlodProxies::sync` by the game and the editor's Play. Proxy and real meshes overlap for
the frames in between, instead of nothing standing there (not verified on screen: the witnesses here have no HLOD
table). Tests: `test_cell_runtime` "a built cell draws once the assets its slices asked for have arrived";
`test_landscape_hlod` "a cell without content gets an entity..." (a built cell keeps its proxy while `drawn` says no);
`test_contentmanager` "an async mesh arrives parsed..." checks `isLoadPending` (its loose-file branch; the pak branch
runs in the packed 16d witness).

Game witness from step 5 (`gamewit`, cells of firs), frames 2-8: with the filter disabled every backend draws the cubes
at frames 4, 6 and 8 (Metal and Vulkan); with it, sky and ground only, then the firs. Cell travel (`HE_GAME_CAMTRAVEL=300`,
1790 frames): Metal median 8.5 ms (step 5: 8.7), worst 44.0 ms at frame 36 in `Render` (startup material work, step 6's);
Vulkan median 8.9 ms, worst 40.2 ms at frame 1. `Extract::allDirty` 8 (Metal) and 9 (Vulkan) times in the run,
`Extract::meshes` at most 0.08 ms.

## Pages from the pack (16d)

`HpakWriter` (`splitClusterChunk`) writes a cooked mesh's CHUNK_CLOD as CHUNK_CLDH: the DAG with every page outside the
roots' closure emptied, plus a page table (entry id `clusterPageId(mesh, page)`, size, `clusterPageHash`), and one pak
entry per such page (`ClusterMesh.h`: `splitClusterPages`, `encodeClusterHead`, `decodeClusterHead`). Loose files keep
CLOD whole; a re-save of a packed mesh writes CLDH back (`ContentManager::saveAsset`). `HE_PACK_CLUSTER_WHOLE=1` packs
whole, the A/B control. Incremental packs re-pack such meshes (`shortcut:` comment in HpakWriter).

The arena (`ClusterArena::bytesReady`, `drainArrivals`): a wanted page whose bytes are missing posts a pool job through
`pageReader` (the backends set it to `ContentManager::detachedMountedEntryReader`). The job reads the entry, checks size,
hash and every cluster on it (`clusterPageValid` on the bytes, never `cm.pages`), and decodes it; the main thread only
copies (`loadPage`, `readVerts`/`readTris`). A failed page is not asked again, its part draws coarser. Eviction drops
the page's bytes. In-RAM pages commit at most 1 MB of decoded geometry a tick (`kCommitBytes`).

Why not MTLIOCommandQueue: pak entries are compressed, optionally encrypted and hash-checked, and the decode has to run
anyway; a pool job on `HpakReader` does all three. Revisit only with uncompressed, unencrypted page entries.

Witness: `$S/pw16` (four icospheres, World first with everything as children, noon), exported with
`test_bench_export_reach` (`HE_REACH_ONLYREACHED=1 HE_REACH_NOBAKE=1`), game run with `HE_CLUSTER_LOD=1 HE_GPU_CULL=1`:

| | Metal paged | Metal whole | Vulkan paged | Vulkan whole |
|---|---|---|---|---|
| peak RSS | 384 MB | 607 MB | 433 MB | 687 MB |
| pages read (of 128 apart) | 11 | – | 21 | – |
| pools | 8 MB | 67.5 MB | 12 MB | 67.5 MB |
| worst ClusterStream / ClusterTables, frames 1-400 | 0.53 / 2.6 ms | 0 / 65 ms | 0.52 / 2.4 ms | 0 / 70 ms |
| median frame | 8.60 ms | 8.67 ms | 10.42 ms | 10.42 ms |

Final frame 850, paged against whole: Metal 147 px > 2 (run-to-run noise of either: 8 and 2), 0 > 32; Vulkan 654 > 2,
0 > 32. The rest comes from the shadow views, which select finer clusters than the camera wants and send no feedback
(not proven per pixel). Frames 2, 3, 4, 6, 8 of the packed game: the spheres, coarse at first, no cube (the `pak://`
branch of `isLoadPending`). Before the decode moved into the job, the main thread spent 5.8 ms validating and up to
10 ms decoding in a tick.

Follow-ups checked: with the shadow cut coarse (`HE_CLUSTER_SHADOW_TEXELS=100000`) paged against whole is 21 px > 2
(noise 8): the 147 px are the shadow views, which send no feedback. `HE_CLUSTER_STREAM=0` with a paged pack drew
nothing sensible before (it switched streaming on in the middle of `ensure()`); a paged mesh now draws as a plain mesh
then (against `HE_CLUSTER_LOD=0`: 6 px > 2). A starved pool (`HE_CLUSTER_ERROR_PX=0.05`, 12 MB, camera travel) read
every wanted page and kept it in RAM (116 reads); entries waiting for room are now capped at `kStageBytes` (8 MB, 26
reads in the same run, RSS 418 MB) and a page's bytes leave RAM once it is in the pools.

Tests (`test_cluster_build`): "a packed DAG's pages come from the pack as the cut wants them" (split, entries byte-equal,
re-save keeps CLDH, arena reads 13 pages with the cut closed throughout, a late arrival after `clear()` goes nowhere);
"a page entry of another build is refused and that part draws coarser".

## Limits

* Pages go by DAG level, and within a level in clusterlod's partition order, which is spatial: a camera 2 m over one
  corner of a 100 x 100 m, 320k-triangle ground needs 23 of 48 pages (48% of the bytes, 4 of 24 source-level pages;
  the mid levels cover most of the ground at one pixel). Re-sorting each level along a Morton curve needed 63%, so the
  build keeps its order (test "a close-up cut of one corner of a wide mesh needs part of its pages only"). Pages only
  ever need earlier pages (tested), and `loadPage` refuses a cycle of needs instead of recursing.

## Handoff

- **Topic / step:** 384, step 16 (cluster streaming), parts a-f, all done
- **Branch / commit:** claude/project-thread-m36wtj @ 70006a2bb (16d), pushed
- **Done:** budgeted page pool with GPU feedback on Metal and Vulkan; pages of a packed mesh read from the pack on demand.
- **Files touched (16d):** `ClusterMesh.h/.cpp`, `HAsset.h` (CHUNK_CLDH), `Assets.h` (`clusterPages`),
  `ContentManager.cpp` (CLDH parse/save), `HpakWriter.cpp` (split), `ClusterArena.h/.cpp`, `MetalRenderer.mm` and
  `VulkanRenderer.cpp` (`pageReader`, log line).
- **Verified:** he_tests cluster_build/hpak/project_exporter/contentmanager/cell_runtime/landscape_hlod/gpu_scene green;
  the tables above (real export, Metal and Vulkan on the M5).
- **Not verified:** GL 4.1 (no cluster path), real NVIDIA/AMD Vulkan, D3D11/D3D12 (step 20); a pack of meshes with
  many more pages than four spheres; eviction of read pages under a small budget in the game (tested on the CPU only).
- **Decisions taken:** one pak entry per page; pool job, not MTLIOCommandQueue; decode in the job; shadows send no
  feedback.
- **Traps:** a hand-built game scene needs its root entity first, or the image is garbage (memory note
  `game-cell-witness-root-entity`); `timeOfDay` 0 is night and looks like a grey screen.
- **Next steps:** 1. step 17 (large worlds: camera-relative instances). 2. step 18.
