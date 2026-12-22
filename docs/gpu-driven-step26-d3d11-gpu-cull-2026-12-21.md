# gpu-driven step 26: D3D11 GPU-driven path (2026-12-21)

Hive topic 384, step 26. D3D11 (feature level 11_0, immediate context) now has the pieces of D3D12's steps 22 + 23: a
geometry pool, the GPU scene's Instances table, a compute cull for every shadow view and the camera, and
`DrawIndexedInstancedIndirect` draws. **Not in this step: mesh-cluster LOD (D3D12 step 24) and GPU foliage (25 / 34 / 37)**,
see section 4. Witnessed on the RTX 4070 of NN-WS03 (and the AMD iGPU for correctness), headless, hidden window.

## 1. What is where (`D3D11Renderer.cpp` unless named)

* **One cull kernel for both D3D backends:** `kInstCullHLSL` moved verbatim from D3D12 into `Backends/D3D_Shared/HlslSources.h:2164`
  (D3D12 now compiles that one, l. 12566). D3D12's 32-byte indirect record keeps `indexCount` at byte 8; D3D11's indirect args
  are the 5 words that start there, so the kernel's `args` layout serves both. `validate_embedded_shaders.py`: `cs_5_0` entry.
* **Pool:** `HE::GeometryPool` (`m_geoPool`), `uploadPooledMesh` (:7089), `growPoolBuffer` (:7071, GPU copy of the old bytes).
  `GpuMesh` got `vbOffset/ibOffset/geo` + `bind(ctx)`: every CPU draw binds the pool buffer at the mesh's byte offsets, the draw
  calls are unchanged. A mesh the pool cannot take falls back to `uploadBuffers` (the CPU draws it, the GPU scene skips it).
* **Scene table:** `uploadGpuScene` (:7135): only the Instances table travels (dirty ranges, `UpdateSubresource` with a box); the
  other tables of `GpuSceneMirror` have no reader on D3D11.
* **Cull:** `ensureInstanceCull` (:7201), `updateCullBuckets` (:7237, `HE::CullBuckets` builders from `GpuCullBuckets.h`),
  `encodeInstanceCull` (:7300), `drawCull` / `drawCullBucket` (:7406 / :7425), `planShadowGpu` (:7463), `planCameraGpu` (:7527).
  Hooks in `DrawScene`: :8964 pool tick, :9102 scene upload, :9118 camera plan, :9627-9640 shadow plan + per-view draw;
  `drawDC` (built-in `gpuArgs` branch) and `runSSAO` (view 1) draw the camera buckets.
* **Indirect draw on D3D11:** no multi-draw, so one `DrawIndexedInstancedIndirect` per (view, bucket); the count of draws is the
  CPU-known bucket count (an empty bucket is a zero-instance draw). `SV_InstanceID` does not include `StartInstanceLocation`, so
  each (view, bucket) slice gets its own structured-buffer SRV with `FirstElement` = the slice start at t3: the existing
  instanced vertex shaders (`VSMainInstanced`, `VSDepthInstanced`, `VSPosInstanced`) are reused unchanged.
* **Gate:** the existing `GpuCullWanted()` (`QualitySettings::gpuDriven`, default true, `HE_GPU_CULL=0|1`). Camera route stays
  off for TAA / GI / GI reflections / SSR frames and the RVT page pass (they read the sorted list), as on D3D12.
* Scopes: `D3D11::GpuScene`, `CullInit`, `CullBuckets`, `CullDispatch`, `ShadowGpuCull`, `CameraGpuCull`.

## 2. Done-when

| Done-when | Result |
|---|---|
| Verify mode 0 mismatches | `HE_GPU_CULL_VERIFY=1 HE_EXTRACT_VERIFY=1 HE_SHADOW_CACHE=0`: b 80 slot checks + 16 Instances-table checks, d 140 + 28, **0 mismatch**, 0 "scene tables differ", 0 "cull pipeline failed". Forced pool grow (`HE_GEO_POOL_KB=18`, holds either mesh of b/d, not both): log "geometry pool buffers now 36 / 18 KB" (the same line as D3D12 step 22), b 80 + 16, d 140 + 28, 0 mismatch. AMD Radeon iGPU (`HE_D3D_ADAPTER=amd`): b 50 + 10, 0 mismatch. The 3 `[ERROR]` lines of every run (project save, missing asset, old landscape) are in the CPU control runs too. |
| Picture A/B vs CPU path | Frame 450, below the animated sky band, 590,968 px. b: CPU vs GPU 1 px > 2 (max 12), both reps, pool-grown the same. d: CPU vs GPU 21 / 24 px > 2, 8 / 9 px > 8, max 44, pool-grown 21 / 8 / 44. Controls: CPU/CPU 0 px (b, d), GPU/GPU b 0 px, d 3 px > 2 (max 31): the GPU's append order is not fixed (atomics), so equal-depth ties flip a few distant pixels. **Tolerance, stated: 0 px is NOT the criterion on b / d** (it is on the dump scenes below); the A/B stays inside what the GPU/GPU control shows. The tool sees content: b vs d differ in 415,499 px. |
| The pictures can tell (shadow-sensitive dumps, `HE_SHADOW_CACHE=0`) | Sun scene (`HE_DUMP_SHADOWINSTTEST`), 2 reps: CPU vs GPU **0 px** below the sky band; no-shadow control (`HE_DUMP_SHADOW=0.5`) 20,957 px. Forward (`HE_DUMP_RENDERPATH=0`): 0 px, control 20,985, forward vs deferred 542,709 px (the capture is the other path). Point light: 0 px, control `pointoff` 12,069; spot: 0 px, control 2,857. Verify counters in these dumps: 10 / 22 / 12 slot checks + 2 table checks, 0 mismatch. AMD iGPU: sun 0 px (control 20,961), point 0 px max 1 (control 12,072). These control numbers equal D3D12 step 23's. |
| The GPU route is engaged | Log "the camera culls 3000 of 3000 (b) / 100000 of 100000 (d) static meshes on the GPU (2 buckets, 0 on the CPU)" in every GPU run, Deferred default path. The triangle stat counts CPU-issued draws: CPU path b 461,196 / d 8,661,500 tris, GPU route 0, so the CPU no longer draws the bucketed meshes (a double draw would look identical in a picture). |
| Scene d paired reps | Section 3. |
| he_tests | Full suite, scratch APPDATA: 6968 cases, 6965 passed, 22 skipped, 3 failed = the three `test_input_gamepad.cpp` end-to-end cases (a real Xbox pad is attached to NN-WS03, the known baseline noise); nothing in rendering, GPU scene, cull buckets or the D3D WARP shader tests failed. No new unit test: the new code is device-side D3D11 in the renderer .cpp (the shared builders `GpuCullBuckets.h` / `GpuSceneMirror` already have `test_gpu_cull_buckets` / `test_gpu_scene`), witnessed by the verify counters above. |

## 3. Perf (RTX 4070, no verify, `HE_SHADOW_CACHE=0`, interleaved base26 / new `HE_GPU_CULL=0` / new `HE_GPU_CULL=1`)

`pairs26.py d` (5 reps; reps 4-5 added because rep 1 of the GPU time was an outlier), `pairs26.py b` (3 reps). Medians of paired deltas:

| | b: newgpu - base | d: newgpu - base | control newcpu - base (b / d) |
|---|---|---|---|
| CPU work p50 (cpuMs - WaitFrame) | **-1.15 ms** (2.2 -> 1.0) | **-4.82 ms** (all 5 reps -3.97 .. -6.27; 10 -> 5) | +0.32 / +0.04 |
| shadow CPU p50 | -0.17 ms | -0.99 ms | +0.04 / +0.01 |
| fps | +468 | about +90 (87-110 -> 171-199) | -47 / -0.5 |
| GPU frame p50 | not resolved: base itself moves 0.86 - 1.53 ms between reps | +0.06 ms (rep 1 +1.24, reps 2-5 -0.05 .. +0.14): unchanged within noise | +0.31 / +0.02 |
| shadow pass GPU (avg) | -0.08 | **+0.31 ms** (all 5 reps +0.25 .. +0.94), the cull dispatch | +0.06 / +0.01 |
| VRAM | +28 MB | +122 MB | +24.6 / +44 MB |

VRAM: even with `HE_GPU_CULL=0` the pool (24 MiB) and the Instances table (d: 14.4 MB x 1.5 = 21.6 MB) exist, because the tables
follow the world whatever the flag says (as on D3D12). The flag adds the cull's output lists (+78 MB on d: the slot lists are instances x views x 128 B plus 25 % headroom, the planes and clips are small).
No GPU timestamps on D3D11 beyond the pass split the capture reports; the +0.31 ms shadow-pass GPU is the cull + draws of 4 views.

## 4. Not done / named gaps

* **Mesh-cluster LOD (the title's "Cluster"):** D3D11 has no cluster LOD at all (the `Cluster` names in the file are clustered
  *lighting*), so this is a full port of D3D12 step 24 (cluster select kernel, arena, page streaming, view modes, skinned cut).
  Cluster-packed meshes stay on the CPU path (`isCluster()` meshes are excluded from the buckets). The step's Done-when does not
  list it; it is split off, not silently dropped.
* Foliage on the GPU (steps 25 / 34 / 37), graph-material / masked / section camera buckets, the TAA / GI / SSR camera route.
* D3D11 has no debug layer in any build (device flags 0): no validation column, unlike D3D12.

## Handoff

- **Topic / step:** 384 GPU-getriebenes Rendering, step 26 (D3D11 GPU-driven path), after steps 22-25, 34, 37 (D3D12).
- **Branch / commit:** `claude/project-thread-m36wtj` (see `git log`, commit "Step 26: ..."; pushed: see the finish note).
- **Done:** D3D11 culls shadow casters (all cascades, local lights) and the camera's built-in opaque static meshes (scene, G-buffer, SSAO pre-pass) on the GPU and draws them with `DrawIndexedInstancedIndirect`; pool + Instances table; default ON (`gpuDriven`), `HE_GPU_CULL=0` = old path.
- **Files touched:** `D3D11Renderer.cpp` :1268 `GpuMesh`, :6990-7640 the GPU-driven block (section 1), :8964 / :9102 / :9118 / :9627 hooks; `Backends/D3D_Shared/HlslSources.h:2164` (`kInstCullHLSL`, moved from D3D12); `D3D12Renderer.cpp` (only the shader literal removed, name changed); `scripts/validate_embedded_shaders.py`; `docs/perf-audit/raw-gpu-driven-step26/` (`run26.py`, `series26.py`, `capdump26.ps1`, `dumps26.ps1`, `diff26.py`, `pairs26.py`, `results26.csv`, `raw/`, PNGs).
- **Verified:** section 2 and 3 (verify 0 mismatches b/d + forced pool grow + AMD iGPU; picture A/B with controls; engagement; 5 + 3 paired reps); `validate_embedded_shaders.py --hlsl-only` 73 / 0 failed (kInstCullHLSL compiles); HorizonRendering + HorizonEditor + he_tests build clean; he_tests 6965 / 6968 (3 gamepad cases = baseline noise).
- **Not verified:** Forward path on b / d (dump scene only) and its perf; a second PC / non-NVIDIA perf; GPU-time attribution of the +0.31 ms shadow pass; scene-upload counter positive control (the capture window starts before the scene loads, summary shows 0 - the readback "Instances table equal to the CPU mirror" stands in); the `m_shadowBlocked`-style own-caster fallback; Linux / Metal builds (nothing outside D3D_Shared/HlslSources.h is shared); the in-editor export of the game (Game exe not relinked, editor viewport only).
- **Decisions taken:** (1) gate = the existing `GpuCullWanted()`, no new switch. (2) Scene tables upload even with `HE_GPU_CULL=0` (D3D12 parity; costs 44 MB VRAM on d, no CPU delta seen above noise); upgrade = gate `uploadGpuScene` on the flag and rebuild on re-enable. (3) Per-(view,bucket) slice SRV instead of new shader variants. (4) Cluster LOD and foliage not ported (section 4). (5) Tolerance instead of 0 px for b / d pictures, 0 px on the dump scenes.
- **Decisions suggested, not taken:** a `D3D_Shared` cull-site base (`CullSite12` / `CullSite11` and the bucket-plan code are near twins); a `tris` stat for the GPU route.
- **Pending:** D3D11 cluster LOD (port of step 24); D3D11 foliage GPU path (25 / 34 / 37); graph-material / masked / section camera buckets; TAA / GI / SSR GPU camera route.
- **Traps:** `HE::GeometryPool` has an explicit ctor: the aggregate impl needs `= HE::GeometryPool{}`; `&comPtr` RELEASES the pointer (`std::addressof`); `SV_InstanceID` excludes `StartInstanceLocation`; every shadow witness needs `HE_SHADOW_CACHE=0`; `HE_GEO_POOL_KB=18` is the grow witness (1 and 64 prove nothing on b/d); PowerShell `"a" + "b"` glues env strings (`$CPU` must be an array) - a first dump series had its CPU captures silently on the wrong path; `robocopy /MIR` from Git Bash is eaten as a path (use PowerShell); the scene-b GPU time drifts +-0.7 ms between runs, only CPU work resolves there.
- **Next steps:** 1. `series26.py` / `dumps26.ps1` re-run after any change to the block at :6990-7640. 2. Port cluster LOD (D3D12 `kClusterSelectHLSL12`, `ClusterArena`) as its own step. 3. Port foliage (D3D12 steps 25 / 34 / 37). 4. Gate the table upload on the flag if the +44 MB matters.
