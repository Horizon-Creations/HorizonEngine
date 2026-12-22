# gpu-driven step 27: OpenGL 4.3+ GPU-driven path (2026-12-21)

Hive topic 384, step 27. OpenGL on a 4.3+ context (Windows / Linux; **not macOS, which stays on 4.1 and the CPU path**) now has
the pieces of D3D11's step 26: a geometry pool, the GPU scene's Instances table, a compute cull for every shadow view and the
camera, and indirect draws (`glMultiDrawElementsIndirectCount` for the shadow views where the context has it, else
`glMultiDrawElementsIndirect`; one `glDrawElementsIndirect` per camera bucket). **Not in this step: mesh-cluster LOD (D3D12 step 24),
GPU foliage (25 / 34 / 37)**, see section 4. Witnessed on the RTX 4070 of NN-WS03 (GL 4.6.0 NVIDIA 621.01), headless, hidden window.

## 1. What is where (`OpenGLRenderer.cpp` unless named)

* **Kernels:** `kInstCullCS` (:3634, the twin of `inst_cull.comp` mode 0 / D3D11's `kInstCullHLSL`: one dispatch per pass for all views,
  `local_size 64`, frustum test, `atomicAdd` into the bucket's instanceCount, model matrix appended at `args[...baseInstance] + slot`) and
  `kInstCompactCS` (:3686, one thread per (view, bucket) packs the non-empty commands and counts them per view). `LinkComputeProgram` :3547
  (replaced the GI file's local `linkCompute` lambda: one helper).
* **Pool:** `HE::GeometryPool` (`GpuDriven::pool`), `PoolMesh` :10581 (grows the two buffers under their names, so every per-mesh VAO
  stays valid), `ConfigureMeshVao` :10549 (`vbOffset` into the pool; instance-rate attribs 4-7 from the scratch VBO *or* a cull's list),
  `ResolveMesh` :10398 (pooled or, when the pool cannot take it, per-mesh buffers). `GpuMesh::ibOffset` / `indices(first)`: **GL has no
  index-buffer bind offset, so every CPU draw adds the mesh's byte offset to its index pointer** (every static-mesh draw site: `mesh->indices()`, `DrawIndexRange(..., ibOffset)`). On 4.1 (`m_gd`
  null) the offsets are 0 and the code is the old per-mesh path.
* **Scene table:** `UploadGpuScene` :10606 (only the Instances table travels, dirty ranges; the other mirror tables have no GL reader).
* **Cull:** `EnsureInstanceCull` :10666 (also picks the count draw: `m_gpuDriven.drawIndirectCount`, glad's 4.6 name or
  `glMultiDrawElementsIndirectCountARB`), `UpdateCullBuckets` :10711 (a template: no `std::function` per frame), `EncodeInstanceCull` :10746,
  `PlanShadowGpu` :10882, `PlanCameraGpu` :10948, `DrawCullViews` :11013 (count draw / plain multi-draw over the depth program's
  instanced twin), `DrawCullBucket` :11040. Hooks in `DrawScene`: :14536 camera plan + `cullPast`, :14701 shadow plan, :14837 per-view draw;
  the G-buffer :15780, forward :16078 and SSAO position pre-pass :8519 loops walk `CPU list + CameraBucketDraws()`.
* **Why instanced programs read the cull's list in place:** `baseInstance` (GL 4.2) offsets the divisor-1 attribs, so the existing instanced
  programs (mat4 at attribs 4-7, `viewProj` a uniform) are reused unchanged; the camera route has one view, the SSAO pre-pass reads view 0.
* **Shared code touched:** `GpuCullBuckets.h/.cpp` `buildShadowBuckets(..., maskedToCpu)` (a Masked caster stays on the CPU where the
  backend draws it through its mask), `MaterialScalars.h/.cpp` `flagMaskedCasters` now returns the count (the bucket rebuild key), test
  `test_gpu_cull_buckets.cpp` (+1 case).
* **Gate / switches:** the existing `GpuCullWanted()` (`HE_GPU_CULL=0|1`). New env: `HE_GL_INDIRECT_COUNT=0` (plain multi-draw),
  `HE_GL_GPU_DRIVEN=0` (no `m_gd` = exactly the macOS / 4.1 path on a 4.3+ context), `HE_GEO_POOL_KB` (pool size, `18` forces growth with data
  in it). Camera route stays off for TAA / GI / GI reflections / SSR / occlusion-culling frames, stills (`RenderSceneImage`, RVT pages),
  graph-material / section / per-entity-param / translucent / landscape / weightmap objects (they stay in the CPU list).
* Scopes: `GL::GpuScene`, `CullInit`, `CullBuckets`, `CullDispatch`, `ShadowGpuCull`, `CameraGpuCull`.

## 2. Done-when

| Done-when | Result |
|---|---|
| Verify mode 0 mismatches | `HE_GPU_CULL_VERIFY=1 HE_EXTRACT_VERIFY=1 HE_SHADOW_CACHE=0`: scene b 32 slot checks + 8 Instances-table checks, d 88 + 22, **0 mismatch**, 0 "scene tables differ", 0 "cull pipeline failed" (the logger prints every 120th frame, so the counts follow the run length). Plain multi-draw (`HE_GL_INDIRECT_COUNT=0`): b 64 + 16, d 56 + 14, 0. Forced pool growth (`HE_GEO_POOL_KB=18`: log "geometry pool buffers now 36 / 18 KB"): b 32 + 8, d 96 + 24, 0. Dump scenes (sun, forward, point, spot): 8 / 8 / 20 / 10 slot checks + 2 table checks each, 0. Count draw: every shadow view logs "count draw agrees" (the packed count equals the non-empty commands: 24 / 66 / 24 / 72 lines in b / d / pool-b / pool-d), 0 disagreements. The 3 `[ERROR]` lines of every run (project save, missing asset, old landscape) are in the CPU / base runs too. |
| Picture A/B vs CPU path | **0 px** (px > 2, max 0) CPU vs GPU in every pair: sun scene (deferred) 2 reps + pool-grown + plain multi-draw + verify run; forward (`HE_DUMP_RENDERPATH=0`); local point and spot light (+ plain multi-draw); scenes b (frame 900) and d (frame 1300) 2 reps each plus the base editor, below the sky band 590,968 px. Controls: CPU/CPU 0, GPU/GPU 0, **base editor vs `HE_GPU_CULL=0` 0 px** (the pool conversion changed nothing), no-shadow control (`HE_DUMP_SHADOW=0.5`) 20,984 px, point-off 12,099, spot-off 2,928, b vs d 436,585. `raw/picture-diffs*.txt`, `png/`. |
| GL 4.1 path untouched | `HE_GL_GPU_DRIVEN=0` (no pool, per-mesh buffers, `ibOffset` 0) vs the base editor: sun 0 px, forward 0 px; point light vs `HE_GPU_CULL=0` 0 px. The macOS compile is **CI only** (see Not verified). |
| The GPU route is engaged | Log "the camera culls 3000 of 3000 (b) / 100000 of 100000 (d) static meshes on the GPU (2 buckets, 0 on the CPU)" and "shadow views draw with glMultiDrawElementsIndirectCount" in every GPU run, none in the CPU / base runs (all 24 perf rows). |
| GL debug | `HE_GL_DEBUG=1` on b and d: the same 3 MEDIUM messages (a program "recompiled based on GL state", 2x "pixel transfer synchronized": the capture readbacks) on the base editor, the CPU path and the GPU path; none new. (`HE_GPU_CULL_VERIFY`'s `glGetBufferSubData` readbacks add "copied from VIDEO to HOST" performance warnings: verify mode only.) |
| he_tests | Full suite, scratch APPDATA: 6969 cases, 6966 passed, 22 skipped, 3 failed = the three `test_input_gamepad.cpp` cases (11 assertions, a real Xbox pad is attached to NN-WS03: baseline). `test_gpu_cull_buckets`: 4 cases, 51 assertions. |

## 3. Perf (RTX 4070, no verify, `HE_SHADOW_CACHE=0`, 3 interleaved reps of base / new `HE_GPU_CULL=0` / new `HE_GPU_CULL=1` / new `HE_GL_INDIRECT_COUNT=0`)

`pairs27.py b d` (`raw/pairs27.txt`). `cpu work` = cpuMs p50 (GL has no `WaitFrame` scope). **The perf reps ran on the build before three edits
that do not touch the draw path** (`UpdateCullBuckets` as a template, the count draw chosen through `m_gpuDriven.drawIndirectCount`, the
`HE_GL_GPU_DRIVEN` switch); every witness of section 2 was re-run on the committed binary (`raw/*final*`), the perf was not. Medians of paired deltas, newgpu - base:

| | b (3000 objects) | d (100000 objects) | control newcpu - base (b / d) |
|---|---|---|---|
| CPU work p50 | **-0.88 ms** (5.6 -> 4.7; reps -1.00 .. -0.69) | **-10.1 ms** (22 -> 12.8 in reps 2-3, -9.1 / -10.1; rep 1 -21.0 is inflated, base 35 ms on a cold program cache) | -0.27 / -0.95 |
| GPU frame p50 | -0.03 ms (base moves 0.82 - 1.13 between reps) | **-6.2 ms** (-17.1 / -6.2 / -5.9; 10.2 -> 4.1 in rep 2) | -0.00 / -0.29 |
| shadow pass GPU avg | **-0.45 ms** (-0.56 / -0.40 / -0.45) | **-3.4 ms** (-7.1 / -3.4 / -2.9) | -0.05 / -0.21 |
| fps | +22.9 (174 -> 198) | +37.7 (43.4 -> 71.2 in rep 3) | +3.8 / +1.7 |
| VRAM | +26 MB | +82 MB | +24 / +24 MB |

VRAM: the pool (16 MB + 8 MB up front) and the Instances table exist even with `HE_GPU_CULL=0` (the tables follow the world, as on D3D11/12);
the flag adds the cull's lists (d +58 MB). **Count draw vs plain multi-draw** (newgpu - newnocount): b GPU frame +0.004 ms, shadow pass +0.04 ms;
d +0.006 / -0.08 ms: **not resolved**, both scenes have 2 buckets (at most one empty command per view). It earns nothing measurable here; the
case it exists for (hundreds of buckets, most empty per view) is not measured. **Scene a (1024 objects) is no witness:** its static meshes
never reach the renderer in this setup ("first scene frame drew 0 objects", no GPU-route log in any of the 12 `perf-a-*` / `probe-a-gpu` runs,
14 fps and 43 ms shadow GPU on base too), so those rows prove nothing and are not quoted.

## 4. Not done / named gaps

* **Mesh-cluster LOD (the title's "Cluster"):** GL has no cluster LOD at all, so this is a full port of D3D12 step 24; cluster-packed meshes
  stay on the CPU path (`isCluster()` excluded from the buckets). Split off, not dropped (as step 26 did for D3D11); the question to the queen
  (request 210) is unanswered.
* Foliage on the GPU (steps 25 / 34 / 37); graph-material / masked / section camera buckets; the TAA / GI / SSR / occlusion camera route.
* The count draw has no camera route (each bucket sets its own program state before its one indirect draw).

## Handoff

- **Topic / step:** 384 GPU-getriebenes Rendering, step 27 (OpenGL 4.3+ GPU-driven path), after step 26 (D3D11).
- **Branch / commit:** `claude/project-thread-m36wtj` (see `git log`, "Step 27: ..."; pushed: see the finish note, CI dispatched, still running).
- **Done:** on GL 4.3+ the shadow views (all cascades, local lights) and the camera's built-in opaque static meshes (G-buffer, forward, SSAO pre-pass) are culled by one compute dispatch per pass and drawn by indirect draws from a geometry pool; default ON (`gpuDriven`), `HE_GPU_CULL=0` = old draws. macOS (4.1) stays on the CPU path.
- **Files touched:** section 1 (`OpenGLRenderer.cpp` :3547-3740 kernels + `GpuDriven`, :10398-11050 the block, :14536 / :14701 / :14837 hooks, every CPU draw site `+ ibOffset`; `OpenGLRenderer.h` member block + `GpuMesh`; `GpuCullBuckets.*`, `MaterialScalars.*`, `tests/test_gpu_cull_buckets.cpp`); `docs/perf-audit/raw-gpu-driven-step27/` (`run27.py`, `series27.py`, `capdump27.ps1`, `dumps27.ps1`, `diff27.py`, `pairs27.py`, `results27.csv`, `raw/`, `png/`; `img/` stays untracked).
- **Verified:** section 2 and 3: verify 0 mismatches (b, d, growth, plain multi-draw, 4 dump scenes), 0 px CPU vs GPU in every pair (sun, forward, point, spot, b, d) with working controls, `HE_GL_GPU_DRIVEN=0` = base pixel for pixel, GL debug no new message, he_tests 6966 / 6969 (3 gamepad = baseline), 3 + 3 paired reps on b / d.
- **Not verified:** the macOS / 4.1 **compile** (no Mac here: CI run is the check; `m_gd` is null there and glad declares every symbol used) and a *real* 4.1 driver (`HE_GL_GPU_DRIVEN=0` runs the 4.1 code on a 4.6 context); the ARB route of the count draw (`glMultiDrawElementsIndirectCountARB` on a 4.3-4.5 context: only the 4.6 core name ran); Masked casters on the GL route (the unit test covers the bucket builder, no scene has a Masked material); pictures of b / d with a forced pool growth (only the sun scene); TAA / GI / SSR / occlusion frames really falling back (conditions read in code, not captured); non-NVIDIA GL (Mesa, Intel, AMD), Linux; many-bucket scenes (count draw perf); the in-editor export (Game exe not relinked).
- **Decisions taken:** (1) **Option R**: on 4.3+ the pool is the *only* store of static meshes (no second copy, no extra VRAM) and every CPU draw adds the mesh's `ibOffset`; the rejected Option Q (a second copy in the pool, CPU sites untouched) doubles mesh VRAM. (2) `baseInstance` + the existing instanced programs, no new shader variants. (3) Count draw only for the shadow views (camera buckets draw one by one, their state differs); plain multi-draw where the context lacks it. (4) Masked casters stay on the CPU, the bucket key includes their count. (5) Camera opacity decided with `ResolveMaterialParams` x tint alpha, as the loops do (GL never calls `resolveMaterialScalars`). (6) Cluster LOD and foliage split off.
- **Decisions suggested, not taken:** gate the table upload on the flag (VRAM +24 MB even off); a shared `UpdateCullBuckets` / plan-code base for D3D11 / D3D12 / GL (near twins); a `tris` stat for the GPU route (the GPU counts its own, the profiler counts draws only).
- **Pending:** GL cluster LOD (port of step 24); GL foliage GPU path (25 / 34 / 37); graph-material / masked / section camera buckets; TAA / GI / SSR GPU camera route; a many-bucket perf witness for the count draw; Vulkan / Metal are other steps.
- **Traps:** `m_gbufferInstancedProgram` exists only after `EnsureDeferredPipelines` (the first forward run never took the camera route: the gate is deferred-only now); a GPU bucket's `DrawCall` has `instanceTotal() == 0`, so every loop that does `glDrawElementsInstanced(instanceTotal())` draws nothing for it (the SSAO pre-pass did: forward cubes lost their AO, 2162 px diff, `png/diff-fwd-before-ssao-prepass-fix.png`); pool growth must keep the buffer *name* (VAOs bind it); SSBO bindings 4-6 are the cluster lights', use 0-3 and 7; **never run two editors / capture scripts at once** (they share the cfg dir and `HorizonEngine.log`: a log with NULs and a camera line from the other run); the first editor start of a chain captures 2000x1125 instead of 1211x650 (size mismatch in `diff27.py`); scene d needs ~1000 frames before its first drawn frame on GL (capture at 1300, warm-up 1500), and one series' b captures at frame 450 came out as a single colour (cause not found; frame 900 works, check `distinct colours` of every picture before trusting a 0 px); `HE_SHADOW_CACHE=0` for every shadow witness; bucket numbers follow first sight (a test must not compare indices across builds).
- **Next steps:** 1. Watch the CI run of this branch (macOS compile is the open check). 2. `series27.py verify|pool|debug` + `dumps27.ps1` after any change to the block at :10398-11050. 3. Port cluster LOD (D3D12 `kClusterSelect...`, `ClusterArena`) to GL as its own step. 4. Port foliage. 5. A many-bucket scene for the count draw.
