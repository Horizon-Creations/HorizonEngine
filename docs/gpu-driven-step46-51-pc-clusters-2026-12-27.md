# GPU-driven rendering, steps 44, 46-49, 51, 52 on PC (2026-12-27)

Clusters on D3D11 and OpenGL, D3D12's camera for every opaque material, the depth pyramid everywhere, the rays' stand-in, DAGs
for older imports, and the measurement of it all with Catania's models. Step 45 (simplification) and step 50 (visibility buffer:
measured, not ported) have their own docs.

## What changed

* **D3D12 (step 47):** the GPU camera takes graph materials, multi-section meshes and TAA / GI / SSR frames
  (`planCameraGpu`, `drawBucketTwin`, `Dims.nPasses`). Before, Catania drew 23.3 M triangles whole here.
* **D3D11 (step 46):** `runClusters`, `drawBuckets`, `planSkinClusters`. One indirect draw per row (no multi-draw).
* **OpenGL 4.3+ (step 46):** `RunClusters`, `cluster_select.comp` embedded by CMake; needs 14 compute storage blocks.
* **Depth pyramid (step 48):** `encodeCameraHiZ` / `EncodeCameraHiZ`; off by default (`OcclusionCulling`), see below.
* **Shadow cut (step 48):** 1/4 texel (was 1/8), `HE_CLUSTER_SHADOW_TEXELS`.
* **Rays (step 49):** `HE::buildGiMeshBvh`, the cut at 2 cm. Metal not done.
* **Older imports (step 51):** `ClusterDagUpgrade`, `ClusterBuild::derivedDag` / `keptDag`, `ExportSettings::clusterDag`. DAGs lie in
  `<project>/Saved/ClusterDags`; the mesh files are not written (checked by hash).

## Witness and method (step 44)

A copy of Catania's models of 2026-12-27 in two project copies: `alt` with the DAGs as they were, `neu` with step 45's.
`dorf` = 61 buildings, trees and lawns on a ground, `feld16` / `feld64` = grain fields. The base build is `69efceb9c`.
A run counts only when no game, Blender or compiler ran during it. Picture tests 1211x650.

## Frame times

RTX 4070, 144 runs, three interleaved repetitions each, AA off, 200 frames a run from frame 100, default pool. "Before" is the base
build with the old DAGs, "now" this branch with step 45's DAGs. Medians of the runs; the delta is the median of the pairs
(smallest..largest) against the CPU path before. GPU ms p50; all p99, CPU and raw rows in `runs.csv`.

| Scene (whole triangles) | API | before, CPU path | before, GPU path | **now** | delta | now, occlusion | VRAM before -> now, MB |
|---|---|---|---|---|---|---|---|
| `dorf nah` (34.5 M) | D3D12 | 8.33 | 8.37 | **2.57** | -5.76 [-5.80..-5.76] | 2.86 | 1654 -> 2605 |
| | D3D11 (frame) | 15.07 | 14.95 | **2.68** | -12.39 [-13.62..-12.23] | 2.91 | 1727 -> 2502 |
| | OpenGL | 4.49 | 4.50 | **1.94** | -2.55 [-2.55..-2.54] | 2.36 | 3635 -> 4240 |
| | Vulkan | 9.35 | 61.62 | **3.40** | -5.96 [-6.07..-5.74] | 3.48 | 1775 -> 3312 |
| `feld16 nah` (23.3 M) | D3D12 | 5.70 | 5.74 | **3.08** | -2.62 [-2.62..-2.61] | 3.83 | 905 -> 1729 |
| | D3D11 (frame) | 5.96 | 5.82 | **3.07** | -2.89 [-2.92..-2.86] | 3.83 | 929 -> 1627 |
| | OpenGL | 3.19 | 3.20 | **2.24** | -0.95 [-0.96..-0.95] | 2.94 | 2865 -> 3317 |
| | Vulkan | 6.88 | 105.06 | **3.57** | -3.31 [-3.39..-3.28] | 4.32 | 1026 -> 2257 |
| `feld64 mitte` | D3D12 | 22.69 | 22.68 | **2.03** | -20.66 [-20.66..-20.60] | 2.51 | 905 -> 2137 |
| | D3D11 (frame) | 22.94 | 22.74 | **2.21** | -20.67 [-21.41..-20.60] | 2.64 | 929 -> 2195 |
| | OpenGL | 11.54 | 11.55 | **1.58** | -9.95 [-9.96..-9.90] | 2.05 | 2864 -> 3634 |
| | Vulkan | 24.37 | 47.99 | **2.51** | -21.87 [-21.94..-21.82] | 2.93 | 1026 -> 2978 |

* **D3D11** is the CPU's frame time p50: with the cut the CPU runs ahead and the timer queries are
  not ready in time, so most samples are lost. A capture that waits for the GPU (`HE_PROFILE_DETAILED=1`, one run) gives 3.08 ms in
  `feld16 nah`, as D3D12.
* **p99 is worse in the village while it streams in.** The run starts at frame 100, when pages still arrive: GPU p99 now 8.8 (D3D12),
  8.5 (OpenGL), 10.9 (Vulkan) against 8.6, 5.3 and 9.6 before, and single CPU frames up to about 110 ms on Vulkan and 30 on D3D12.
  From frame 900 on (one run each): GPU p99 6.4, 2.1, 6.7.
* **Found by this series:** near its budget the cluster pool grew page by page and was uploaded whole each time (75 times 460 MB in the
  village, about 200 ms a frame on Vulkan). Fixed in `ClusterArena::alloc` (10 uploads); the "now" rows, and the village's with
  occlusion, are measured with the fix, the other occlusion rows before it.
* Vulkan's GPU path before drew from buffers in system memory; that is its 48 to 105 ms.
* The clusters cost 0.5 to 2 GB of VRAM here (part of Vulkan's before was in system memory and not counted).

## Pictures (RTX 4070 unless noted)

What the cut changes, D3D12, `dorf nah`, new DAGs, against the CPU path; the last row is the control:

| | px > 2 | > 8 | > 32 | RMSE |
|---|---|---|---|---|
| cut, as shipped (3.70 M of 34.47 M triangles) | 177944 | 93012 | 25627 | 13.02 |
| camera at 0.01 px, shadows as shipped | 5780 | 1985 | 770 | 2.34 |
| camera as shipped, shadows at 0.001 texel | 176627 | 92887 | 25613 | 13.01 |
| both at (almost) no error | 3881 | 1742 | 681 | 2.14 |
| **control:** full meshes, camera turned by about a third of a pixel | 315964 | 149875 | 38269 | 17.60 |

So the difference is the camera's cut, not the shadow's, and it is smaller than a third of a pixel of camera turn. What stays with
both at no error are coplanar window panes whose draw order differs (z-fighting in the model).

| `dorf nah` | D3D12 | D3D11 | OpenGL | Vulkan |
|---|---|---|---|---|
| camera triangles, old DAGs; CPU path 34.47 M | 2 987 148 | 2 987 148 | 2 987 148 | 2 987 148 |
| ... with occlusion | 2 206 418 | 2 206 418 | 2 222 935 | 2 206 460 |
| CPU path vs GPU route without clusters, px > 2 | 0 | 1 | 2 | 3 |
| cut vs cut with occlusion, px > 2 | 2 | 15 | 2 | 2 |
| moved objects under TAA, CPU vs route without clusters, > 2 / > 8 | 0 / 0 | 6 / 3 | 1 / 0 | 126 / 17 |
| moved objects under TAA, CPU vs cut at no error, > 8 / > 32 | 2954 / 250 | 3487 / 335 | 2811 / 241 | 3050 / 263 |
| skinned column, whole vs cut, > 2 | step 24 | 69 (edges) | 69 (edges) | step 24 |
| ... coarse cut (sensitivity) | step 24 | 2300 | 3243 | step 24 |

* The GPU route without clusters takes only the ground: multi-section meshes need the cut. With clusters all 62 of 62 meshes
  (`dorf`) and 17 of 17 (`feld16`) go over the GPU.
* Moved objects: the same pair standing still differs by 3219 / 245 (D3D12), so moving adds nothing. There is no negative control
  (velocity left out) for them.
* TAA, GI, SSR: D3D12, D3D11, OpenGL checked. The lines that differ under TAA (6192 px on the Radeon, 0 on the RTX) are the editor's
  grid, which lies in the ground's plane; the rounding differs per card.
* Radeon iGPU: D3D11 whole vs CPU 1 px, Vulkan runs clean (GPU time 120.6 -> 76.2 ms, one run each). OpenGL on the Radeon was not
  tested (no switch picks the adapter).
* D3D12 debug layer: the same two messages as the base build; the count is higher only because the stats lines split repeats.
  Vulkan validation: 0.
* Pool budget: 512 MB (the default) against 1500 MB: 45 px > 2, 0 > 32 (`feld16`), 7 px (`dorf`).

## Shadow cut and occlusion (step 48)

Shadows drawn new every frame (`HE_SHADOW_CACHE=0`: a moving sun), 3 runs each, GPU p50 ms (delta to 1/8); the error is the picture
against shadows at 0.001 texel, D3D12, px > 8 / > 32 / RMSE:

| texels | dorf D3D12 | dorf Vulkan | feld16 D3D12 | feld16 Vulkan | error dorf | error feld16 |
|---|---|---|---|---|---|---|
| 1/8 | 12.27 | 12.69 | 10.95 | 11.09 | 72 / 13 / 0.39 | 11022 / 858 / 2.07 |
| **1/4** | 8.24 (-4.03) | 8.69 (-4.00) | 7.81 (-3.14) | 8.10 (-2.98) | 82 / 15 / 0.41 | 12271 / 1175 / 2.29 |
| 1/2 | 5.84 (-6.42) | 6.37 (-6.31) | 5.62 (-5.33) | 5.92 (-5.18) | 149 / 19 / 0.46 | 14324 / 1980 / 2.76 |
| 1 | 4.49 (-7.79) | 4.93 (-7.76) | 4.13 (-6.82) | 4.69 (-6.41) | 271 / 21 / 0.51 | 15703 / 2555 / 3.04 |

1/4 it is: 1/2 doubles the large differences in the field. While nothing moves the cached shadow costs nothing either way.
Occlusion stays off by default: it costs 0.1 to 0.8 ms in all three views on every API. In the village it hides 13 % of the cut's
triangles, less than the pyramid costs. A view behind a wall, where it should pay, was not measured.

## Rays and older imports (steps 49, 51)

* Stand-in, D3D12 `dorf nah`: buildings 0 px; new DAGs 11 785 px > 8, mean brightness +0.02; old DAGs 51 750 px.
  Time with GI and its reflections on, 3 paired runs, GPU p50, full meshes -> stand-in: D3D12 2.83 -> 2.71 ms
  (-0.12 [-0.13..+0.01]), Vulkan 3.59 -> 3.35 ms (-0.27 [-0.59..+0.03]): no sure gain in time. VRAM 3237 -> 2795 MB and
  5053 -> 3849 MB. D3D11 and OpenGL were not timed with GI.
* Running editor: 16 meshes of `dorf` and 3 of `feld16` got their DAGs in the background, handed over together. The hand-over costs
  2 to 3 frames of about 1.2 s for three 1.3 M meshes; on the next start they are there at load, no hitch logged, same picture (0 px).
* Export: the game (D3D12, OpenGL) runs 16 DAGs with the new builder's counts (5059 clusters against 4769 in the old file).

## Tests

Whole `he_tests` on `a090055d4`: one failure of 6976 (`test_landscape_reload`, a wait that ran out under full load; 3 of 3 alone).
After the shadow default: `test_cluster_build`, `test_gpu_cull_buckets`, `test_shadow` green. Embedded shaders: 155 compile.
CI (`42eeb09e7`, run 52161056914): Linux, lavapipe, Windows and macOS green; Metal compiles, its shader strings too. The last code
commit (`e04e39299`, run 52184413094, the pool's growth): Linux, lavapipe and Windows green, macOS cancelled without a result.

## Limits

* Drawn whole: moved vertices (WPO), cut-out, blended and displaced materials. Catania's test scenes have none. Neither the DAG
  builder nor the cut knows them; Metal the same.
* D3D11 and OpenGL: no GPU foliage, no Clusters view, no velocity for skinned meshes (none of it is new).
* Metal: step 48's hierarchy walk and step 49's stand-in do not exist there; steps 50 and 51 and the shared shadow default and
  pool growth are not looked at on a Mac.
* The visibility buffer stays off (step 50). Steps 38-43 need a Mac and were not touched.
* Vulkan keeps two index pools per site (one per frame in flight), D3D12 one; probably most of its higher memory (not broken down).

## Handoff

- **Topic / step:** 384, steps 44-52. **Branch:** `claude/project-thread-m36wtj`; worktree `F:\hw384`, build `F:\hw384b`, tools and raw
  pictures `F:\hw384x` (`mess.py <plan>` measures when the machine is free, `tab.py` tables, `wit.py`, `matrix.sh`, `lod.sh`,
  `sch.sh`, `beweg.sh`, `skin.sh`, `exp.py`, `spiel.py`). Raw rows: `docs/perf-audit/raw-gpu-driven-step46/runs.csv`.
- **Next:** 1. the user decides on the merge (PR 261 conflicts with `main`). 2. Mac: 38-43, compile and look at the shared changes.
  3. If wanted: WPO in the cut (needs a bound on the offset), one Vulkan pool per site, clusters for cut-out plants.
- **Traps:** "without clusters" is no whole-mesh reference (see above), use `HE_CLUSTER_ERROR_PX=0.00001`. Freeze the build before a
  series. `HE_CLUSTER_DERIVE=0` keeps a witness from upgrading its own project copy.
