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

## Limits

* Pages go by DAG level, and within a level in clusterlod's partition order, which is spatial: a camera 2 m over one
  corner of a 100 x 100 m, 320k-triangle ground needs 23 of 48 pages (48% of the bytes, 4 of 24 source-level pages;
  the mid levels cover most of the ground at one pixel). Re-sorting each level along a Morton curve needed 63%, so the
  build keeps its order (test "a close-up cut of one corner of a wide mesh needs part of its pages only"). Pages only
  ever need earlier pages (tested), and `loadPage` refuses a cycle of needs instead of recursing.
* On the GPU, evictions were not seen: the witness has one 2-page mesh. The CPU test covers them.

## Handoff

- **Topic / step:** 384, step 16 (cluster streaming), parts a-c of e
- **Branch / commit:** claude/project-thread-m36wtj @ f2bfcf1b4 (pushed: yes)
- **Done:** budgeted page pool with GPU feedback on Metal and Vulkan; missing pages draw coarser.
- **Files touched:** `ClusterMesh.h` (selectedResident, closeResidency), `ClusterArena.h/.cpp` (streaming, tick),
  `MetalRenderer.mm` (`clusterSelectKernel`, `StreamClusters`, the upload block in `SelectClusters`),
  `cluster_select.comp`, `VulkanRenderer.cpp` (`streamClusters`, `selectClusters` upload block, `dispatchClusterSelect`).
- **Verified:** he_tests cluster/auto_lod/gpu_caps/shadow_cache 38 cases green; the image table above.
- **Not verified:** real NVIDIA/AMD Vulkan, D3D11/D3D12 (no cluster path there yet, step 20).
- **Decisions taken:** camera feedback only drives residency; records upload whole on change (snapshot), geometry in
  place; root cut as the fallback run.
- **Pending:** 16d pages from disk (partial reads per page, hash per page, worker decode).
- **Traps:** `HE_CLUSTER_POOL_MB` is read at the first `ensure()` of each arena; the pools grow by 4 MB steps (min), so
  the log shows 8 MB for a 0.9 MB arena.
- **Next steps:** 1. 16d. 2. step 17.
