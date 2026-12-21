# GPU-driven rendering, step 34: D3D12 foliage clusters and the FoliageCull CPU cost (2026-12-21)

Spec: Hive topic 384, step 34. Follows `docs/gpu-driven-step25-d3d12-foliage-2026-12-21.md` (read its Handoff first). Two parts:
(1) the foliage cluster stage, the twin of Vulkan's `foliage_cluster.comp`; (2) the CPU cost of `FoliageCull`.

## What it does

**Cluster stage.** A level mesh with a cluster DAG (`StaticMeshAsset::clusters`, opaque material, DAG's vertex count == the drawn
mesh's) gets `FolSlot12::cluFirst/cluCount/cslot0` from `ClusterArena::ensureOwnVertices` (indices into the mesh's own vertices,
so the draws use the pool's vertex buffer and `baseVertex`). After the cull's dispatches `encodeFoliageClusters` runs
`kFoliageClusterHLSL12`: one thread per plant the cull appended to such a slot, against every cluster of its DAG: skip if the
group error <= threshold, skip if the refined group's error > threshold (the camera's metric in every view, so a shadow casts
what the camera draws), then the cluster's sphere against the view's planes with the cull's wind reserve. A pass copies the
plant's 128 B slot to the cluster's own run. The plain whole-mesh record of a clustered slot stays but is not drawn:
`drawFoliageSrv` draws `cluCount` records of `S.cargs` (cull signature, arena index buffer `F.cib`), `drawFoliageTwin` the same
through the DrawIndexed-only signature with `S.clist` as the per-instance buffer. `HE_FOLIAGE_DAG=0` draws every mesh whole.

`shortcut:` a cluster run is as big as its slot's plant cap (every plant can pass every cluster): budget `k_folCluEntries` =
2^20 entries (128 MB) per site, over it the slots draw whole (one WARN). Dispatch X covers the largest cap (no indirect dispatch).

**FoliageCull memo.** `encodeFoliageCull` builds a key of everything the call reads (views, clips, the slots' meshes and cluster
ranges, the arena generation, the camera metric, store buffers, `HE::foliageCullKey` over every layer's parameters and jobs) and,
equal to the site's last, returns without planning, uploading or dispatching: args/out/cargs/clist stay as they were. The level
bytes are at their fixed point after one run, so skipping the second run does not move them. `HE_FOLIAGE_CULL_MEMO=0` and
`HE_GPU_CULL_VERIFY=1` run every call. `foliageCullKey` is in the shared layer (`FoliageGpuCull.cpp`), 20 edits tested.

## Measured (RTX 4070, D3D12, hidden window, scene a = 1M plants, still camera, `AntiAliasing=0`, 3 interleaved reps, medians)

| main-thread foliage = ExtractFoliage + FoliageCull | GPU path | CPU path |
|---|---|---|
| replay off (`HE_FOLIAGE_MEMO=0`, a moving camera; step 25's protocol) | 0.105 (0.097 + 0.008) | 0.243 |
| replay on (editor default, a standing camera) | 0.113 (0.105 + 0.008) | 0.071 |

Step 25 had 0.280 vs 0.245 (FoliageCull 0.172-0.175 ms). Memo off, same build, replay off: 0.311. **Done-when (CPU share below the
CPU path's): met with the replay off, NOT met with the replay on** (0.113 vs 0.071: the CPU path replays its extract for a
standing camera, the GPU layers re-plan every frame, `FoliageGpuJobs` 0.070 ms). Scene a's GPU frame p50 (paired, GPU path
lower in 6/6 pairs): 6.6 vs 8.8 ms (replay off), 7.0 vs 8.9 (on); the memo skipping the 1M-plant cull on a standing camera is
the likely cause (not isolated), a moving camera misses the memo.

Pictures (`docs/perf-audit/raw-gpu-driven-step34/`, `ab34.py`, `capdump25.ps1 -OutDir`, `diff25.py`/`diffppm.py` with `DIFF_DIR`):
- **Scene a** (2 plant meshes, no DAG: 0 cluster slots, so this checks that nothing else moved): still c0/c1, fly c1, GPU path vs
  `HE_FOLIAGE_DAG=0` vs `HE_FOLIAGE_GPU=0`: px over 2 = 0 (max 1 against the CPU path); GPU/GPU repeats 0; debug layer 0 errors.
- **Foliage witness with a DAG** (`HE_DUMP_FOLIAGEMESH=dagsub HE_DUMP_FOLIAGEMAT=graph HE_DUMP_FOLIAGETEST=2000`, a 6x16x16
  cube-sphere, 49 clusters, scale 1.5-3; log: `16 slots, 784 cluster slots`), camera looking down (`nd-*`: y 7, z -30, pitch -35):
  GPU/GPU 0 px; **threshold 0.001 px (the finest cut everywhere) vs whole mesh 0 px**; default 1 px vs whole 13 px over 2 (max 138,
  silhouettes); 64 px (negative control) vs default 183 px over 2; memo off / `HE_GPU_CULL_VERIFY=1` vs default 0 px; far view
  (y 40, z -120, pitch -20): fine vs whole 0 px, default vs whole 3920 px over 2 (silhouettes of 2000 simplified plants).
  Debug layer 0 errors in every run (the 4-5 WARNs are the baseline).
- A near view with the horizon in frame is not a witness: CPU vs CPU already differs by 8348 px (animated sky).

Unit: `foliageCullKey` test (test_foliage_gpu_cull), 287 foliage/cluster/instancing cases green with scratch APPDATA;
`validate_embedded_shaders.py`: 73 HLSL + 74 GLSL compile (the new shader included). CI fix for the queen's request 209:
`test_graph_instancing` counted the D3D12 sites as in step 24; step 25 added two on purpose (`foliageGpuPossible` reads the switch
before any layer is asked, `foliageMaterialReady` builds the G-buffer twin only for a layer it let through), so the expectation is
now per backend (D3D11 2/1, D3D12 3/2, Vulkan 1/4) with the reason in the test. `test_collab_controller` (macOS) is not touched.

## Handoff

- **Topic / step:** 384, step 34. Branch claude/project-thread-m36wtj, commit with this doc (pushed: see the result post).
- **Done:** D3D12 foliage cluster stage (DAG meshes draw as clusters in G-buffer, SSAO pre-pass, shadows, graph twin); FoliageCull
  memo; `test_graph_instancing` expectations; `dagsub` witness mesh.
- **Files:** `D3D12Renderer.cpp` l. 1274 `kFoliageClusterHLSL12`, 13134 `ensureFoliageClusters`, 13231 `prepareFoliageGpu` (slot
  assignment), 13369 `encodeFoliageClusters`, 13477 `encodeFoliageCull` (memo key), 13727 `drawFoliageSrv`, 13764 `drawFoliageTwin`,
  7028 arena invalidation, 16965 `m_cluWanted` now set before `prepareFoliageGpu`; `FoliageGpuCull.{h,cpp}` `foliageCullKey`;
  `DumpGroundWitnesses.cpp` `dagsub`; `scripts/validate_embedded_shaders.py`; `tests/test_foliage_gpu_cull.cpp`,
  `tests/test_graph_instancing.cpp`.
- **Not verified:** `D3D12::FoliageCluster` GPU time and the budget fallback (scene a has no DAG; the witness has 2000 plants);
  a 1M-plant DAG field; AMD iGPU; Vulkan/D3D12 picture parity of the cut; `HE_GPU_CULL_VERIFY` covers the cull's counts only,
  not the clusters (the finest-threshold == whole-mesh picture is the check); TAA/GI/SSR frames (path off by design); the whole
  `he_tests` suite.
- **Decisions taken:** memo keyed on content (jobs are rebuilt every frame, a serial would never hit); primary criterion measured with
  the replay off (a moving camera is what the replay cannot help); cut metric = the camera's in every view; cut-out materials keep
  whole meshes (as Vulkan); **Only suggested:** replaying the GPU layers' records in `extractFoliage` for a
  standing camera (below).
- **Pending (closed by step 37, `docs/gpu-driven-step37-foliage-gpu-replay-2026-12-21.md`: 0.060 vs 0.071 ms):** CPU share with the replay on is above the CPU path's (0.113 vs 0.071 ms). Estimate, not measured: the GPU path's
  base is 0.035 ms (component walk) + 0.070 jobs; replaying `out.foliageGpu` (add the GPU plans to the replay key, copy
  `FoliageGpuLayer` jobs) would land near 0.055. Not done: a copy of the jobs costs about what the memo key does, and the gain is
  0.02 ms on a standing camera.
- **Traps:** the dump views need pitch down (sky is animated); `HE_CLUSTER_ERROR_PX=0.001` gives the finest cut for an exact A/B;
  `HE_DUMP_FOLIAGEMESH=dag` is one never-cut cluster (only `dagsub` exercises the cut); the memo key's pointers change once when a
  buffer grows (one extra miss); `capdump25.ps1` needs `-OutDir` for another step's folder; raw/img of the runs are not committed
  (113 + 90 MB), `results.csv` and the PNGs are.
- **Next steps:** 1. the replay of GPU records above, if the standing-camera CPU share matters. 2. a 1M-plant DAG scene to time
  `D3D12::FoliageCluster` and try an indirect dispatch off the counts. 3. TAA route (velocity pass reads the sorted list). 4. old/new
  binary A/B.
