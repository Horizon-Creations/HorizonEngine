# GPU-driven step 23: D3D12 GPU culling + ExecuteIndirect for the opaque draws (camera and shadows)

Hive topic 384, step 23 (NN-WS03, Windows, RTX 4070 + AMD iGPU). Vulkan had this in steps 7/12; D3D12 got the GPU scene and the
geometry pool in step 22, this step puts the cull and the indirect draws on top of them. `HE_GPU_CULL=0` is the old CPU path.

## 1. What changed

All in `src/HE_Rendering/src/Backends/D3D12/D3D12Renderer.cpp` unless noted.

- **`inst_cull` as a compute shader.** `kInstCullHLSL12` (:1108, cs_5_0, the twin of `inst_cull.comp`): one thread per static mesh entity,
  plane test against every view, `InterlockedAdd` on the bucket's record (byte 12 = instanceCount), the slot `{clips[2v]*model,
  clips[2v+1]*model}` in `outList[view*listLen + bucketBase + k]`. One dispatch per site (`encodeInstanceCull` :12274), not per view.
- **ExecuteIndirect.** Command signature `{SRV root param, DRAW_INDEXED}`, 32-byte records (`k_cullRecord`: VA, indexCount,
  instanceCount, firstIndex, baseVertex, startInstance), cached per (root signature, SRV param) in `cullSignature` (:12205). The pool's
  VB/IB are bound once (`bindCullPool`). `drawCullView` draws every bucket of a view (shadows), `drawCullBucket` one bucket (camera:
  each bucket has its own material state). Resource states ride the step-22 `GpuBuf12`/`toState`.
- **Shadow route** (`planShadowGpu` :12444, called :15726). Buckets per mesh (`buildShadowBuckets`); one dispatch fills every cascade
  and every local-light layer; the depth pass issues one ExecuteIndirect per view over the instanced depth PSO. The CPU culls only what
  no bucket takes (non-resident meshes, a local light's own bucketed caster = `m_shadowBlocked`).
- **Camera route** (`planCameraGpu` :12512, called :15214). Buckets keyed by what `GeometryPass` batches by (mesh, material, tint,
  shadow opt-out); drawable = not cluster / landscape / weightmap, contributes to AO, no sections, no param override, not transparent, built-in
  material. View 0 = scene / G-buffer pass ({viewProjClean, I}), view 1 = SSAO position pre-pass ({viewProjClean, view}). Each pass
  that walks the opaque list gets one `DrawCall` per bucket (`m_camDraws`, `gpuArgs` = bucket) from `GeometryPass::execute` on the
  bucket's representative, rebuilt on `site.serial`; `drawDC12` answers `gpuArgs` at :16523, `runSSAO` at :9125. `FrameCull::cullPast`
  skips the prefix the GPU took. **A frame with TAA, GI or SSR stays on the CPU camera** (their pre-pass / velocity pass reads the sorted list).
- **Backend-free bucket builders** (`include/HorizonRendering/GpuCullBuckets.h`, `src/GpuCullBuckets.cpp`): `CullBuckets`,
  `buildShadowBuckets`, `buildCameraBuckets<Drawable>` (inline), `countVisibleBucketed`. Test: `tests/test_gpu_cull_buckets.cpp` (3 cases).
  The backends are static libs, so the members the inline template calls carry `HE_RENDERING_API`; `he_tests` lists the .cpp itself.
- **Gate.** `gpuCullReady` (:12223): a real frame (`mbRealFrame`), then `QualitySettings::gpuDriven` (**default true**) with the
  `HE_GPU_CULL=0|1` override. A cull pipeline that fails to build is logged once as an error ("the GPU cull pipeline failed, the CPU path stays") and the CPU path runs for the session.
- **Witnesses in the engine.** `HE_GPU_CULL_VERIFY=1`: every bucket slot's count read back and compared to `countVisibleBucketed` on the
  CPU, and `verifyInstancesTable` (:12404, once per frame) compares the GPU Instances table to a CPU snapshot (step 22's open request).
- **Masked casters.** D3D12 has no cut-out shadow path (the CPU path draws masked casters solid as well), so masked meshes ride the
  opaque buckets with the same result on both paths.

## 2. Verified (D3D12, RTX 4070, debug layer on for the verify rows; binary = `new23` HorizonRendering.dll 93847BD6800C, HorizonEditor.exe 095E15B0B58C; the source differs from that build by one comment line only)

Scenes b (3000 objects) and d (100000), cam `0,25,90,0,-0.25`. Raw: `docs/perf-audit/raw-gpu-driven-step23/` (`results23.csv`, `raw/`,
scripts `run23.py` `series23.py` `diff23.py` `pairs23.py` `capdump23.ps1`; the BMP/PPM captures are not committed, the diff images and the PNGs are).

| Done-when | Result |
|---|---|
| `HE_GPU_CULL_VERIFY` 0 mismatches, b and d | b: 80 slot checks + 16 Instances-table checks, 0 mismatch; d: 150 + 30, 0 mismatch; 0 debug-layer errors. WARN lines: the same two kinds as the CPU run (ClearRenderTargetView clear-value mismatch, a PSO RTV message), no new kind; the number of lines differs run to run (b 24 vs 8, d 38 vs 9) because the log collapses repeats by timing, not because the GPU route adds messages. |
| Picture A/B vs CPU inside the control | Capture frame 450, below the animated sky band. b: CPU vs GPU 91 px of 590,968 differ, all by 1 (px > 2 = 0); d: 233 px differ: 228 by 1, 4 by 2, 1 by 14 (the only px > 8). Same in both reps. Controls CPU/CPU and GPU/GPU: 0 px, max 0. **Tolerance, stated:** 0 px is not reachable (atomic append order and the matrix multiply rounding decide equal-depth ties), so the criterion is px > 2 / px > 8 / max / mean per pair. |
| The pictures can tell | Shadow-sensitive dump scene (`HE_DUMP_SHADOWINSTTEST`, `HE_SHADOW_CACHE=0`): CPU vs GPU 0 px differ below the sky band (px > 2, px > 8, max 0) with both routes on (the default), in the sun scene and in the local point-light and spot-light scenes (r1 and r2, each also with the verify counters: 10 / 22 / 12 slot checks + 2 table checks, 0 mismatch, 0 debug-layer errors). The sky band differs in the CPU/CPU control too (animated), so it is excluded. The shadow route alone (stage 1) was 0 px as well, not re-run on the final binary. Negative controls on the same capture: no shadows 20958 px, no point light 12069, no spot light 2857, no AO 1272, so a dropped caster or a dead SSAO pre-pass would show. |
| The GPU route is engaged, not skipped | log "the camera culls N of M static meshes on the GPU (K buckets, P on the CPU)"; draw counts `shadow=0` for the CPU-side shadow list under the camera route. |
| Tests | `he_tests` full suite 6961 passed, 21 skipped, 0 failed (scratch APPDATA); `test_gpu_cull_buckets` 3 cases. |

## 3. Perf (scene d, paired deltas of 3 interleaved reps base / new CPU (`HE_GPU_CULL=0`) / new GPU; medians; not "base vs new in one run")

`base23` = the same tree before the step. The control (new binary, `HE_GPU_CULL=0` vs base) is inside the noise on every metric, so
the deltas below are the GPU route, not the build.

| Scene d | base | GPU route | delta (median of 3 paired) |
|---|---|---|---|
| CPU work p50 (frame minus WaitFrame) | 15.7 / 11.9 / 11.0 ms | 6.3 / 5.9 / 5.6 ms | **-5.5 ms** (every rep -5.3 .. -6.9) |
| fps | 62 / 82 / 89 | 152 / 163 / 171 | +78 |
| Shadow pass, CPU scope p50 | 1.54 / 1.22 / 1.16 ms | 0.13 / 0.13 / 0.12 ms | -1.04 ms |
| GPU frame p50 | 3.80 / 3.89 / 3.68 ms | 3.93 / 4.26 / 4.27 ms | **+0.54 ms (worse, not attributed: not measured)** |
| Shadow pass GPU avg | 1.18 / 1.13 / 1.01 ms | 1.25 / 1.33 / 1.42 ms | +0.22 ms |
| VRAM | 457.2 MB | 550.1 MB | **+92.9 MB** (instance-list and args rings, grown x1.5) |

Scene b (3000 objects, CPU path already ~1.3 ms): CPU work -0.34 ms (-0.23 .. -0.53), GPU p50 +0.43 ms, VRAM +3.06 MB. The GPU
cull + indirect draw costs a few hundred us of GPU time at both sizes; the scene d win is the CPU side, which was the bottleneck there.

## 4. Not in this cut

TAA / GI / SSR frames (camera stays on the CPU); graph-material (masked, WPO), section and per-entity-param camera buckets; the velocity
pass; Hi-Z occlusion, clusters, foliage (steps 8/11/12 on Vulkan); a count buffer (see decisions); D3D11 / GL 4.5; Vulkan's and Metal's
own `buildBuckets` (`VulkanRenderer.cpp:11594`, `MetalRenderer.mm:10529`, `:23043`) still duplicate `GpuCullBuckets.h`.

## Handoff

- **Topic / step:** 384 GPU-getriebenes Rendering, step 23 (D3D12 GPU culling + ExecuteIndirect), after step 22.
- **Branch / commit:** `claude/project-thread-m36wtj`, stage 1 `54edbacd0`, stage 2 + doc see `git log` (pushed: see finish note).
- **Done:** D3D12 culls shadow casters (all cascades, local lights) and the camera's built-in opaque static meshes (scene / G-buffer / SSAO pre-pass) on the GPU and draws them with ExecuteIndirect. Default ON (`QualitySettings::gpuDriven`), `HE_GPU_CULL=0` = old path.
- **Files touched:** `D3D12Renderer.cpp` :1108 HLSL, :12130-12600 CullSite12 / ensureInstanceCull / cullSignature / encodeInstanceCull / drawCull* / verify / planShadowGpu / planCameraGpu, :15214 and :15726 hooks, :16523 drawDC12 branch, :9125 runSSAO branch; `GpuCullBuckets.h/.cpp`; `tests/test_gpu_cull_buckets.cpp`; both CMakeLists.
- **Verified:** section 2 (verify 0 mismatches b/d; picture A/B within controls; dump scenes with negative controls; he_tests 6961/0 failed) and section 3 (paired reps).
- **Not verified:** AMD iGPU run of this step; the `m_shadowBlocked` own-caster fallback (needs a local light whose own mesh is bucketed, never produced in the witness scenes); a Metal / Linux build (the new `GpuCullBuckets.cpp` is in HorizonRendering's source list; no Metal/Vulkan code includes the header; the Windows editor build, which links all backends but Metal, is what ran); CI (not waited for); GPU +0.4-0.5 ms is measured but its cause is not.
- **Decisions taken:** (1) no count buffer: the command count is the CPU-known bucket count, an empty bucket is an empty draw (`shortcut:` comment at :12113); upgrade = `ExecuteIndirect` with a count buffer when a profile shows the empty draws. (2) Masked casters ride the opaque buckets (no D3D12 cut-out path). (3) TAA/GI/SSR frames keep the CPU camera: simplest correct split, their passes read the sorted list. (4) No new switch: the route follows the existing `QualitySettings::gpuDriven` (default true), so D3D12 now takes it by default. (5) Picture A/B uses a tolerance with CPU/CPU and GPU/GPU controls, not 0 px.
- **Decisions suggested, not taken:** migrate Vulkan's and Metal's `buildBuckets` onto `GpuCullBuckets.h` (one source for the predicate); trim the rings (x1.5 growth costs +93 MB on d).
- **Pending:** graph-material / masked / section camera buckets; TAA / GI / SSR GPU route (velocity pass); Hi-Z, clusters, foliage on D3D12; D3D11 / GL 4.5 reuse of the builders; attribute the +0.5 ms GPU.
- **Traps:** every shadow witness needs `HE_SHADOW_CACHE=0` (a still camera skips the pass); the step-20 scenes cannot tell shadow errors, use `HE_DUMP_SHADOWINSTTEST` plus a no-shadow control; the D3D12 backend is a static lib (inline templates calling non-exported members need `HE_RENDERING_API`); `he_tests` compiles rendering sources itself (add new ones to `tests/CMakeLists.txt`); the sky band (top quarter) is animated, compare below it; recipe in memory `gpu-cull-witness-recipe-d3d12`.
- **Next steps:** 1. GPU-time attribution (timestamps around dispatch vs draws) to see where the +0.5 ms sits.  2. Camera buckets for graph materials / sections.  3. Move Vulkan and Metal to the shared builders.
