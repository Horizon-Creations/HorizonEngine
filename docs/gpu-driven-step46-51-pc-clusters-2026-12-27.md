# GPU-driven rendering, steps 46-51 on PC: state of 2026-12-27

Clusters on D3D11 and OpenGL, D3D12's camera for every material, the depth pyramid everywhere, the rays' stand-in, DAGs for
older imports. Commits `17bdcf5f7` and the one after it. Step 45 has its own doc.

## What changed

* **D3D12 (step 47):** the GPU camera takes graph materials, multi-section meshes and TAA / GI / SSR frames
  (`planCameraGpu`, `drawBucketTwin`, `Dims.nPasses`). Before, Catania drew 23.3 M triangles whole here.
* **D3D11 (step 46):** `runClusters`, `drawBuckets`, `planSkinClusters`. One indirect draw per row (no multi-draw).
* **OpenGL 4.3+ (step 46):** `RunClusters`, `cluster_select.comp` embedded by CMake; needs 14 compute storage blocks.
* **Depth pyramid (step 48):** `encodeCameraHiZ` / `EncodeCameraHiZ`; off by default (`OcclusionCulling`).
* **Rays (step 49):** `HE::buildGiMeshBvh`, the cut at 2 cm. Metal not done.
* **Older imports (step 51):** `ClusterDagUpgrade`, `ClusterBuild::derivedDag`, `ExportSettings::clusterDag`.

## Verified (pictures 1211x650, RTX 4070 unless noted)

| Scene `dorf nah`, old DAGs | D3D12 | D3D11 | OpenGL | Vulkan |
|---|---|---|---|---|
| camera triangles, CPU path 34.47 M | 2 987 148 | 2 987 148 | 2 987 148 | 2 987 148 |
| ... with occlusion | 2 206 418 | 2 206 418 | 2 222 935 | 2 206 460 |
| shadow triangles | 43 692 872 | same | same | same |
| CPU path vs GPU route without clusters, px > 2 | 0 | 1 | 2 | 3 |
| CPU path vs cut, px > 2 / > 32 | 113279 / 17504 | 113381 / 17530 | 109702 / 16370 | 111004 / 17222 |
| cut vs cut with occlusion, px > 2 | 2 | 15 | 2 | 2 |
| cut vs cut, two runs, px > 2 | 2, 0 | 25, 26 | not run | not run |

* `feld16 mitte` with GI, SSR: GPU route vs CPU path 0 px (D3D12 on the AMD iGPU, OpenGL). With TAA 6192 px (D3D12) and 731 px
  (OpenGL) differ, on D3D12 only in the ground's thin lines. Not explained; rounding of the instanced twin is a guess.
  In that scene "without clusters" puts only the ground on the GPU: the fields have sections and stay on the CPU.
* D3D12 debug layer: two messages, neither compared with the base build. Vulkan validation: 0.
* Stand-in, D3D12 `dorf nah`: buildings 0 px; new DAGs 11 785 px > 8, mean brightness +0.02; old DAGs 51 750 px.
* Tests: whole suite before the last commit: 5 failed cases, 4 of them source counters (fixed), `test_engine_api_direct` once
  (10/10 alone afterwards). After it only nine files were run, all green.

## Not measured, not verified

* **No frame times.** VALORANT, then Blender ran throughout; every measuring run was thrown away. No before/after table exists.
* D3D11 with TAA, GI, SSR (the matrix was cut off when the adapter changed). Moved objects' velocity on any backend. Skinned
  cuts on D3D11 and OpenGL. AMD on OpenGL. Metal compile (CI run 52137690669 was still going, for `17bdcf5f7`).
* Step 51 in the running editor and in an export. Closing the editor waits for a running build.

## Handoff

- **Branch:** `claude/project-thread-m36wtj`; worktree `F:\hw384`, build `F:\hw384b`, tools and raw pictures `F:\hw384x`
  (`mess.py M 25` measures plan M when no game and no Blender runs; `matrix.sh`, `wit.py`, `test.ps1`, `bau.ps1`).
- **Next, in order:** 1. `mess.py M` (144 runs; PAUSE only holds new Blender runs 90 s). 2. CI result, Metal. 3. The gaps
  above. 4. Step 50: measure `HE_VISBUFFER=1` on Vulkan first, then decide the D3D / GL ports and software raster (not begun).
  5. Defaults: shadow cut (`HE_CLUSTER_SHADOW_TEXELS`, 1/8 texel gives 43.7 M triangles), occlusion, pool budget. 6. Steps 44, 52.
- **Limits so far:** WPO, masked, blended and displaced materials draw whole; no GPU foliage on D3D11 / OpenGL; no Clusters
  view there; coplanar faces may flip a few pixels between frames (the cut's draw order is not fixed).
