# GPU-driven rendering, step 25: D3D12 foliage GPU cull (2026-12-21)

Spec: Hive topic 384, step 25 "D3D12: Foliage-GPU-Cull und Foliage-Cluster-Pfad". **Stage 1 (GPU cull) is done; stage 2 (the
foliage cluster/DAG stage, Vulkan's `foliage_cluster.comp`) is not started.** Done-when (a) picture A/B on scene a + a foliage
witness and (b) the ExtractFoliage CPU cost are met for stage 1; the cluster path is the one part of the step that is open.

## What it does

Foliage layers the renderer made eligible (`RenderWorld::foliageGpuWanted` / `foliageGpuEligible`, the step-8 handshake) are
planned by `FoliageExtract` as jobs only; the CPU writes no plant matrix. `kFoliageCullHLSL12` (twin of `foliage_cull.comp`)
tests per plant: draw distance, level + hysteresis (a byte per plant), thinning, the plant's own sphere per view. It writes the
step-23 128 B `{mvp, model}` slots and 32 B indirect records, so every existing instanced PSO and the cull `ExecuteIndirect`
signature draw foliage: G-buffer (`drawDC12`: the graph material's instanced twin, or the built-in instanced PSO for a layer
without a graph material, which is what scene a has), SSAO pre-pass (`runSSAO`), shadow depth (`renderDepthLayer`). The
backend-free half (which views a job meets, slot caps, the verify oracle) is `FoliageGpuCull.{h,cpp}` (shared layer), tested by
`tests/test_foliage_gpu_cull.cpp`. `ShadowCache::trackFoliage` got `staticToo` (D3D12 keeps all meshes in its static map).
`HE_FOLIAGE_GPU=0` switches it off; `HE_GPU_CULL_VERIFY=1` compares the GPU counts per (view, slot) with the oracle. When a frame
cannot take it (TAA, GI, GI reflections, SSR, forward) one INFO line names why (`foliage stays on the clusters ...`).

`shortcut:` 128 B per plant per view (not the 16 B pose the Vulkan/Metal kernels write): reusing the step-23 slot format let every
instanced PSO and signature stay untouched; budget `k_folEntries` = 2^21 slots per site (256 MB), beyond it the layer stays CPU.

## Measured (RTX 4070, D3D12, hidden window)

- **Scene a** (1M plants, `F:\hw384x\scenes\a.hescene`, the step-20 runner `ab25.py`, `AntiAliasing=0` because TAA frames stay on the
  CPU camera since step 23), cells still and fly x shadow cache on (the default) and off, 2 reps each side: CPU vs GPU path
  px over 2 = 0 in the four still cells (max 1 level); fly: 1 px over 8 (max 23, the same pixel in both reps, a plant on a
  boundary); controls CPU/CPU and GPU/GPU max 0 in every cell. `HE_GPU_CULL_VERIFY=1` on the fly run: 26 verify lines, 0
  mismatches; debug layer 0 errors. The cache-on cells run `trackFoliage(..., staticToo)` for real, fly adds `cameraMoved`.
- **Foliage witness** (`HE_DUMP_FOLIAGETEST`, `capdump25.ps1` + `diff25.py`, below the animated sky): default cube field, masked,
  wind, scale 1.5-3, 3-level LOD scene with the camera inside the field, a cube with a cluster DAG (`FOLIAGEMESH=dag`: drawn
  whole, as the CPU path does on D3D12): px over 2 = 0 in every cell (max 1; LOD scene 0); controls max 0. Negative controls (no
  shadow, no AO, other seed, no foliage) differ by 1321 to 513202 px. Verify 0 mismatches in all of them.
- **ExtractFoliage on scene a, in the real editor loop** (`he_perf_capture` via `ab25.py --perf`, replay off `HE_FOLIAGE_MEMO=0`,
  300 frames after 400, 3 interleaved pairs): `ExtractFoliage` p50 0.248 / 0.244 / 0.242 ms (clusters) -> 0.106 / 0.106 / 0.106 ms
  (jobs), -57 %. **But the GPU path adds `D3D12::FoliageCull` (the planner's per-job view masks plus the table upload and
  dispatch) at 0.172 / 0.175 / 0.171 ms, so the main-thread foliage cost in total is 0.28 ms against 0.24 ms: no CPU win on this
  scene.** GPU frame p50 (CPU path / GPU path): 8.93 / 9.47 / 9.14 against 9.15 / 9.16 / 9.18 ms: no difference outside the noise.
- **ExtractFoliage alone on a 500k field with 2 LOD levels** (the skipped test "extract cost of a 500k field" in
  `test_foliage_cluster.cpp`, 3 runs): 0.452 / 0.441 / 0.442 ms -> 0.028 / 0.028 / 0.027 ms (-94 %). Backend-independent.
- Same field on the real renderer (`HE_DUMP_GPUTIME=300`, 3 interleaved pairs): GPU frame 3.02 / 2.88 / 3.03 ms (GPU path) against
  2.39 / 3.03 / 3.11 ms (CPU path), paired deltas +0.64 / -0.15 / -0.09 ms.

## Bug found by the witness

The LOD scene first showed every plant on level 0 (180 verify mismatches). FXC warned `X3557: loop only executes for 0
iterations`: the ternary `k < 4 ? from0[k] : from1[k - 4]` has a dead arm with a negative index, FXC read it as out of bounds
while unrolling the level loop and dropped the loop. Fixed with `k & 3`; `validate_embedded_shaders.py` now fails on X3557 (all 146
embedded shaders pass).

## Not met / not done

- **Foliage cluster path (DAG clusters of foliage meshes on D3D12): not started.** Layers whose mesh has a DAG are drawn whole by the
  GPU path (picture equal to the CPU path's on D3D12, which has no foliage DAG draw either).
- **The CPU win is not there on scene a:** the extract drops 0.14 ms but `FoliageCull` costs 0.17 ms. The planner tests every job's box
  against every view (camera, SSAO, the shadow cascades) every frame; skipping it while the camera and the jobs stand still, or a
  GPU-side job test, is the next lever. Only on a field with many LOD straddlers (the 500k test) is the extract dominant.
- Scene a was run with `AntiAliasing=0`; the editor default (TAA) keeps foliage on the clusters, as every GPU route of step 23.
- No old/new binary A/B was run (it needs a second build); the picture reference is the same binary with `HE_FOLIAGE_GPU=0`.

## Handoff

- **Topic / step:** 384, step 25. Branch claude/project-thread-m36wtj, commits 210e296f4 (stage 1), ac544fb7a, and the one with this
  doc (pushed, see the result post).
- **Files:** `D3D12Renderer.cpp` l. 1169 `kFoliageCullHLSL12`, block "GPU foliage": `foliageGpuPossible` 13043, `foliageMaterialReady`
  13072, `prepareFoliageGpu` 13098, `encodeFoliageCull` 13220, `planFoliageShadow` 13394, `drawFoliageSrv` 13420, `drawFoliageTwin`
  13431; draw hooks 9459 (SSAO), 17208 (shadow), 17909 (graph twin), 18018 (built-in); `FoliageGpuCull.{h,cpp}`;
  `ShadowCache.{h,cpp}` `trackFoliage(..., staticToo)`; `tests/test_foliage_gpu_cull.cpp`; `scripts/validate_embedded_shaders.py`
  (X3557); witnesses and runners in `docs/perf-audit/raw-gpu-driven-step25/` (`capdump25.ps1`, `diff25.py`, `ab25.py`, `diffppm.py`).
- **Verified:** he_tests foliage_gpu_cull (2 cases), shadow_cache (11), foliage_lod (13), foliage_cluster (29), gpu_cull_buckets (3)
  green with scratch APPDATA; validator 72 HLSL + 74 GLSL compile; witnesses and perf above. **Not verified:** the whole `he_tests`
  suite; AMD iGPU; D3D11/GL (no foliage GPU path); camera views other than 0/1; TAA/GI/SSR frames (path off by design); 1M plants
  against the 2^21-slot budget under SSAO + 5 cascades (scene a fits; a bigger field falls back, untested); `D3D12::FoliageCull` GPU
  time (only whole-frame GPU time was measured).
- **Decisions taken:** 128 B slots instead of the 16 B pose (see `shortcut:`); a shared `FoliageGpuCull` layer for the planner and
  the oracle; eligibility only once meshes and pipelines are ready (a candidate draws as clusters first); a layer without a graph
  material is drawn by the built-in instanced G-buffer PSO through `drawFoliageSrv` (scene a needs it). **Only suggested:** the
  cluster stage and the planner cache.
- **Traps:** FXC drops a ternary-dead-arm loop silently (X3557); `HE_DUMP_FOLIAGEMESH=sphere` uses an unregistered mesh id, the GPU
  path never engages (use the cube); in dump mode `Application::m_frameIndex` stays 0, so `HE_PROFILE_CAPTURE` records nothing there
  (use `HE_DUMP_GPUTIME`, or the editor loop with a stored scene); a generated scene with foliage loses its plants in the editor's
  old-landscape conversion unless it is the step-20 `a.hescene`; the editor default (TAA) never takes the path, check the
  `foliage stays on the clusters` line; `capdump25.ps1 -Env` needs explicit `=0/=1`; `python3` is `py -3` here.
- **Next steps:** 1. foliage cluster stage on D3D12 (`foliage_cluster.comp` twin on top of `ClusterArena::ensureOwnVertices`, per-plant
  per-cluster tests writing the step-24 records). 2. cut `FoliageCull`'s CPU cost (planner cache for a standing camera, or job
  masks on the GPU) so the CPU total drops on scene a. 3. a TAA route (velocity pass reads the sorted list). 4. old/new binary A/B.
