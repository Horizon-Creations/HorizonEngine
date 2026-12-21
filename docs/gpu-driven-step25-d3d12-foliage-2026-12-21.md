# GPU-driven rendering, step 25: D3D12 foliage GPU cull (2026-12-21)

Spec: Hive topic 384, step 25 "D3D12: Foliage-GPU-Cull und Foliage-Cluster-Pfad". **Stage 1 (GPU cull) is done; stage 2 (the
foliage cluster/DAG stage, Vulkan's `foliage_cluster.comp`) is not started.** Done-when (a) picture A/B and (b) ExtractFoliage cost
are met for stage 1.

## What it does

Foliage layers the renderer made eligible (`RenderWorld::foliageGpuWanted` / `foliageGpuEligible`, the step-8 handshake) are
planned by `FoliageExtract` as jobs only; the CPU writes no plant matrix. `kFoliageCullHLSL12` (twin of `foliage_cull.comp`)
tests per plant: draw distance, level + hysteresis (a byte per plant), thinning, the plant's own sphere per view. It writes the
step-23 128 B `{mvp, model}` slots and 32 B indirect records, so every existing instanced PSO and the cull `ExecuteIndirect`
signature draw foliage: G-buffer (`drawDC12`), SSAO pre-pass (`runSSAO`), shadow depth (`renderDepthLayer`), graph-material twin
(model matrix from per-instance VB slot 1). The backend-free half (which views a job meets, slot caps, the verify oracle) is
`FoliageGpuCull.{h,cpp}` (shared layer), tested by `tests/test_foliage_gpu_cull.cpp`. `ShadowCache::trackFoliage` got `staticToo`
(D3D12 keeps all meshes in its static map). `HE_FOLIAGE_GPU=0` switches it off; `HE_GPU_CULL_VERIFY=1` compares the GPU counts
per (view, slot) with the oracle.

`shortcut:` 128 B per plant per view (not the 16 B pose the Vulkan/Metal kernels write): reusing the step-23 slot format let every
instanced PSO and signature stay untouched; budget `k_folEntries` = 2^21 slots per site (256 MB), beyond it the layer stays CPU.

## Measured (RTX 4070, D3D12, hidden window)

- **Picture A/B, CPU clusters vs GPU path** (below the animated sky band; `capdump25.ps1` + `diff25.py`): default cube field, masked,
  wind, scale 1.5-3, 3-level LOD scene with camera inside the field: px over 2 = 0 in every cell (max 1 level; LOD scene max 0);
  controls CPU/CPU and GPU/GPU max 0. Negative controls (no shadow, no AO, other seed, no foliage) differ by 1321 to 513202 px.
- **Verify** (`HE_GPU_CULL_VERIFY=1`, debug layer on): GPU = oracle for camera views 0/1 and the shadow views, 0 mismatches, 0 debug
  layer errors. Non-foliage scene (`SHADOWINSTTEST`): GPU on/off 0 px; 4 old clear-value warnings only.
- **ExtractFoliage CPU cost** (extractor only, 500k-plant field, 2 LOD levels, camera inside, replay off `HE_FOLIAGE_MEMO=0`; the
  skipped test "extract cost of a 500k field" in `test_foliage_cluster.cpp`, 3 runs): clusters 0.452 / 0.441 / 0.442 ms ->
  GPU jobs 0.028 / 0.028 / 0.027 ms (-94 %). Backend-independent: it is the same extract Vulkan/Metal use.
- **GPU frame** (`HE_DUMP_GPUTIME=300`, same field, 3 interleaved pairs): GPU path 3.02 / 2.88 / 3.03 ms, CPU path 2.39 / 3.03 /
  3.11 ms; no difference outside the noise (paired deltas +0.64 / -0.15 / -0.09). `Render()` CPU is vsync-bound (16.7 ms) here.

## Bug found by the witness

The LOD scene first showed every plant on level 0 (180 verify mismatches). FXC warned `X3557: loop only executes for 0
iterations`: the ternary `k < 4 ? from0[k] : from1[k - 4]` has a dead arm with a negative index, FXC read it as out of bounds
while unrolling the level loop and dropped the loop. Fixed with `k & 3`; `validate_embedded_shaders.py` now fails on X3557 (all 146
embedded shaders pass).

## Not met / not done

- **Foliage cluster path (DAG clusters of foliage meshes on D3D12): not started.** Layers whose mesh has a DAG are drawn whole by the
  GPU path (the DAG is ignored, as `HE_FOLIAGE_DAG=0` does on Vulkan).
- **Scene a was not compared against the pre-step-25 binary:** no foliage in it, so the new code is inactive by construction; the
  check run is GPU on/off on a prop scene plus the debug layer. A real old/new A/B needs a second build.
- The in-editor perf runs (`he_perf_capture`) could not measure foliage: the project scene conversion to tiles drops the plants
  (they only scatter in the dump witness), so the extract number comes from the test, the GPU number from `HE_DUMP_GPUTIME`.

## Handoff

- **Topic / step:** 384, step 25. Branch claude/project-thread-m36wtj, commit 210e296f4 (stage 1) + this doc/test (pushed, see post).
- **Files:** `D3D12Renderer.cpp` l. 1169 `kFoliageCullHLSL12`, 12965 block "GPU foliage" (`foliageGpuPossible` 13043,
  `prepareFoliageGpu` 13087, `encodeFoliageCull` 13209, `planFoliageShadow` 13383, `drawFoliageSrv` 13409, `drawFoliageTwin` 13420),
  draw hooks 9459 (SSAO), 17197 (shadow), 17898 (colour); `FoliageGpuCull.{h,cpp}`; `ShadowCache.{h,cpp}` `trackFoliage(...,staticToo)`;
  `tests/test_foliage_gpu_cull.cpp`; `scripts/validate_embedded_shaders.py` (X3557); witness scripts in `docs/perf-audit/raw-gpu-driven-step25/`.
- **Verified:** he_tests foliage_gpu_cull (2 cases), shadow_cache (11), foliage_lod (13), foliage_cluster (29), gpu_cull_buckets (3)
  green with scratch APPDATA; validator 72 HLSL + 74 GLSL compile; witnesses above. **Not verified:** full he_tests suite; AMD iGPU,
  D3D11/GL (no foliage GPU path there); camera views other than 0/1; foliage with the `dag` mesh on the GPU path; TAA/GI/SSR frames
  (the path stays off there, as on Vulkan); a 1M-plant field on the GPU (the 2^21-slot budget was not stressed).
- **Decisions taken:** 128 B slots instead of the 16 B pose (see `shortcut:`); a shared `FoliageGpuCull` layer for the planner/oracle;
  eligibility only after meshes + pipelines are ready (a candidate draws as clusters first). **Only suggested:** the cluster stage.
- **Traps:** FXC drops a ternary-dead-arm loop silently (X3557); `HE_DUMP_FOLIAGEMESH=sphere` uses an unregistered mesh id, the GPU
  path never engages (use the cube); in dump mode `Application::m_frameIndex` stays 0, so `HE_PROFILE_CAPTURE` records nothing there;
  `capdump25.ps1 -Env` needs explicit `=0/=1`; `python3` is `py -3` here.
- **Next steps:** 1. foliage cluster stage on D3D12 (`foliage_cluster.comp` twin on top of `ClusterArena::ensureOwnVertices`, per-plant
  per-cluster tests writing the step-24 records). 2. an old/new binary A/B of scene a. 3. a 1M-plant stress against `k_folEntries`.
