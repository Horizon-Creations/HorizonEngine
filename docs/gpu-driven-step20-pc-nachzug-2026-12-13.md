# GPU-driven step 20: the PC catch-up (2026-12-13)

Topic 384, step 20. NN-WS03 (Windows 11, RTX 4070 + Radeon iGPU), branch `claude/project-thread-m36wtj`. Scope: the step-15
shadow cache on the real Windows drivers (Vulkan with the validation layer, then D3D12, D3D11, GL 4.3+). Steps 16+ and
the other gaps (section "Not done") stay open.

## What landed

| Backend | Shadow cache | How |
|---|---|---|
| Vulkan (NVIDIA) | already there (Mac bee) | validated, see below; `keptMove` / `forEachView` instead of its own copy of the arithmetic |
| D3D12 | **new**, default on | `D3D12Renderer.cpp` shadow pass: static array + scratch layer (`CreateCommittedResource`, 3 + 1 layers, DSV per static layer), rect clear with `ClearDepthStencilView(rects)`, `CopyTextureRegion` with a box for the moves and the static-to-final copies, three barrier phases per frame (A static draws, B copies, C final draws) |
| D3D11 | **new**, default on, **whole layers only** | static array only; `ShadowPageCache::finish(false)` turns a cascade that would need a rect or a move into a whole one, a cascade with nothing to do is kept |
| GL 4.3+ (NVIDIA 4.6) | already there (GL 4.1 scheme) | `CopyShadowRect` uses `glCopyImageSubData`; GL 4.1 / macOS keeps the depth blits |

Shared (`HorizonRendering/ShadowCache.h`): `keptMove(c, yUp, Move&)` (the whole-texel move of the kept maps, through the
scratch layer) and `forEachView(c, yUp, f)` (the cascade's draws for the frame, pass 1 before pass 2, in the rows of the
backend) replace the arithmetic that Vulkan and GL each had; D3D12 uses them too. `finish(bool partialCopies)` is the D3D11
mode. Metal keeps its own copy of that arithmetic (not buildable here).

Also: `GetFrameGpuStats` of D3D12 and D3D11 now fills the VRAM of the process and the OS budget (DXGI
`QueryVideoMemoryInfo`; Vulkan and Metal did, D3D and GL showed 0 / 0). GL: still 0 / 0.

Windows build breaks found on the way (both from step 16, fixed): `ClusterArena.h` declared `kMissSelf = 1u, kMissRefined = 2u`
in one statement, MSVC C2487 on the second name in the exported class (no TU that includes the header compiled);
`test_cluster_build.cpp` used POSIX `setenv` / `unsetenv`. The d2cdea474 fix of a `makeImage` call that a comment had
swallowed was already upstream (7d9367c66) and dropped in the rebase.

## Verified (NN-WS03, Release, hidden window, vsync off, `HE_GPU_DEBUG` = validation / debug layer on)

Scenes of the `Test` project (F:\hw384x): a = 1024 objects, b = 3000, d = 100000. Cases: `still`; `fly` (`HE_PERF_CAM_FLY=0.08`)
and `spin` (`HE_PERF_CAM_SPIN=0.004`) both stopped at frame 200 (D3D12/D3D11/Vulkan) or 520 (GL: the scene arrives late in
frames) and photographed at frame 450 / 1500. Every cell is a picture A/B between runs: two reps with the cache off, two with
it on; "px>8 / px>32 / max" = pixels whose max channel differs by more than 8 / 32 of 255, and the largest difference. The
off/off and on/on columns are the controls (same switch, two runs); the four off/on columns are the A/B.

**Vulkan** (RTX 4070, validation layer): 0 validation errors in 71 runs (logs in `raw/`). Exactly 2 WARN lines per run, always the same:
"Vertex attribute at location 1 / 2 not consumed by vertex shader" (the shadow and depth pipelines reuse the scene vertex
input; left as it is). Also clean: `HE_GPU_CULL=1` on all scenes, the cluster LOD witness (`HE_DUMP_CLUSTERTEST=6`,
`HE_GPU_CULL=1 HE_CLUSTER_LOD=1`, cache off and on, and LOD off: 3 dumps, 0 errors, 2 WARN, the three pictures are equal
to the pixel), the foliage witness (`HE_DUMP_FOLIAGETEST=20000`, `HE_GPU_CULL=1`, cache off / on: 0 errors, pictures equal).

| scene | case | gpu cull | off/off | on/on | off/on (4 pairs) |
|---|---|---|---|---|---|
| a | still | - / gc1 | 0/0/3, 0/0/3 | 0/0/1, 0/0/1 | 0/0/3 .. 0/0/0 |
| a | fly | - / gc1 | 0/0/5, 0/0/0 | 0/0/1 | **1**/0/9 (one pixel, both) |
| a | spin | - / gc1 | 0/0/1 | 0/0/0, 0/0/1 | 0/0/4, 0/0/1 |
| b | still, fly, spin | - / gc1 | 0 | 0 .. 2 | 0 .. 2 |
| d | still, fly, spin | gc1 | 0/0/1, 0/0/0, 0/0/0 | 0/0/0, 0/0/5, 0/0/0 | 0/0/0 .. 0/0/5 |

After the rebase onto step 16 and the move to `keptMove` / `forEachView`, the same Vulkan scene a fly picture with the cache
on is within 5 of 255 of the earlier one (0 px over 8), not bit-identical: step 16 and stage A2 came in between.

**D3D12** (debug layer): no error. WARN counts per scene (39 / 10 / 9: `ClearRenderTargetView` clear values and a pixel shader
that expects a bound RT) are the same with the cache on and off. The box `CopyTextureRegion` on depth is accepted by the
debug layer and gives the right pictures. All 9 cells: 0 px over 8; scene a fly: max 8 (off/off control 1); the other cells 0.

**D3D11**: still, spin: 0/0/0 in all scenes. fly: 0/0/0 in all scenes with whole layers (final design). The first version
(rects: box `CopySubresourceRegion` on the depth maps, a rect reset from a cleared layer) gave 1885 .. 3467 px over 8
(max 77 .. 103) in fly of every scene, the same numbers in all four pairs while the controls were 0, and nothing in still
and spin (they copy whole layers only). Which part was wrong was not isolated: the engine has no D3D11 debug layer.

**GL** (NVIDIA 4.6, `glCopyImageSubData`): scenes a and b, all cases: 0/0/0 everywhere, controls too. The fly run draws
shifted cascades (0,+-1 and 1,1 texels in the log), so the copies were used; scene d not run on GL (a run of scene a already
takes 70 s there at 1500 frames).

**Tests**: `he_tests --source-file=*test_shadow_cache.cpp`: 8 cases, 98 assertions pass (new: the backend's copies and draws
in both row orders; the whole-layer mode of `finish(false)`).

## Measured: the cache cost 20 ms of CPU a frame at 100k casters, now 2.9 ms

Scene d (100k objects, 25k visible, RTX 4070, 2000x1125, vsync off, debug layer / validation **off**), paired reps: cache off
then on, three times, interleaved, 300 frames each after 400 warm-up (`perf.py run`, `perf.py table`; p50s).

**Found by the first reps.** With the cache on, D3D12 scene d ran at 34 fps instead of 115: CPU p50 29 ms instead of 8.5, and
every GPU pass 4x slower (the GPU idled behind the CPU and clocked down; GPU p50 12.2 ms against 3.2, the `Shadow` pass
itself 0.000 ms). The cause is the CPU scope `D3D12::ShadowCache` (20.5 ms a frame; D3D11 23.1 ms): `ShadowPageCache::trackObjects`,
shared by every backend, hashed every caster byte by byte (FNV-1a over ~200 bytes with a runtime-sized copy per field) into a
`std::unordered_map` that was rebuilt every frame (a node per object). Before: `perf_before_hash_fix.md`.

**Fix** (`ShadowCache.cpp`, `ShadowCache.h`; no change in what is marked): the hash goes a word at a time with a compile-time
word count (`mixv`; each step is a bijection of the hash, so one changed word always changes it); the two maps become flat
vectors in list order that keep their storage; a frame whose caster list has the same keys in the same order (the common
case, the extractor's order is stable) is compared pairwise, a list that changed shape is compared by key (both sorted, the
hash part of the order, so a changed entry is one gone and one new, both marked). New test: "a caster list that changed shape
marks only what came or went". Steps measured on D3D12 scene d still: hash only (byte-wise, runtime size -> word-wise) 24.2 ms
(no gain: `raw/*hashonly*`), plus flat vectors 9.6 ms, plus the compile-time word count **2.9 ms** (the 18 cache-on runs
below: 2.86 .. 2.93).

After the fix (`perf_after_fix_d3d.md`; CPU p50 and GPU p50 in ms, off / on, three reps each):

| D3D12 d | GPU p50 off / on | CPU p50 off / on | Shadow pass off / on |
|---|---|---|---|
| still | 3.22/2.54, 3.23/2.84, 3.25/2.33 (median delta -0.68) | 8.7/11.3, 8.6/11.2, 8.5/11.3 | 0.96 / 0.000 |
| fly | 3.34/3.92, 3.23/3.89, 3.33/3.86 (+0.58) | 8.4/11.5 .. 8.5/11.5 | 0.96 / 0.71 |
| spin | 3.26/3.94, 3.23/3.91, 3.22/3.90 (+0.67) | 8.4/12.0 .. 8.6/11.9 | 0.96 / 1.24 |

| D3D11 d (whole layers) | GPU p50 off / on | CPU p50 off / on | Shadow pass off / on |
|---|---|---|---|
| still | 3.20/3.68, 3.39/3.78, 3.20/2.36 (+0.40, noisy) | 8.5/11.3, 10.5/11.8, 8.4/11.1 | 0.92 / 0.000 |
| fly | 3.38/3.68, 3.23/3.62, 3.27/3.13 (+0.30) | 8.3/11.3 .. 8.4/11.1 | 0.92 / 0.42 |
| spin | 3.20/3.80, 3.20/3.71, 3.23/3.78 (+0.55) | 8.5/12.2 .. 8.3/12.3 | 0.91 / 1.19 |

**What that says.** Scene d on this GPU is CPU-bound (8.5 ms CPU, 3.2 ms GPU) and its shadow pass is only ~0.96 ms, so
the cache has nothing to win there: still saves the pass (0.96 ms GPU), flying and spinning cost about as much as drawing
everything (the redraw is a scissored or a whole-layer pass of everything that moved, plus the static-to-final copies), and the
tracking costs +2.9 ms CPU a frame for 100k casters. **On scene d the cache is a small net loss on D3D12 and D3D11 (frame time = the
CPU time, 8.5 -> 11.3 .. 12 ms).** The gain the step-15 doc measured (Präsi, 39 ms of shadow GPU time per frame on Metal) needs a
scene whose shadow pass is expensive; none of the Windows test scenes has one (the Präsi palette is not on this machine).
Open question for the queen: a switch that turns the cache off for a scene whose shadow pass is cheap (cost model: tracking
~29 ns per caster against the last measured `Shadow` GPU time), see Handoff.

| Vulkan d (400 -> 1500 warm-up, fixed build only: no before run) | GPU p50 off / on | CPU p50 off / on | Shadow pass off / on |
|---|---|---|---|
| still | 3.33/2.49, 3.34/2.53, 3.34/2.52 (-0.82) | 9.2/11.9, 9.2/11.7, 9.2/11.8 | 0.94 / 0.002 |
| fly | 3.36/3.84, 3.36/3.83, 3.37/3.82 (+0.47) | 9.2/12.1 .. 9.1/12.1 | 0.94 / 0.62 |
| spin | 3.32/4.04, 3.33/4.02, 3.34/4.00 (+0.70) | 9.1/12.8 .. 8.9/12.5 | 0.94 / 1.30 |

Vulkan's `Vk::ShadowCache` scope: 3.08 .. 3.11 ms a frame, the same as D3D (it is the same code). The Vulkan reps are the
tightest of the three (+-0.02 ms between reps here, the +-1.5 ms drift of earlier runs did not show; paired anyway).

**GL 4.6 (NVIDIA), scene a (1024 objects), GL's shadow pass is the expensive one** (GL timer queries work in this capture, warm-up 1500
frames; no before run for the tracking, its cost here is 0.033 ms for 1024 casters):

| OpenGL a | GPU p50 off / on | CPU p50 off / on | Shadow pass off / on |
|---|---|---|---|
| still | 11.68/3.36, 11.43/3.29, 11.45/3.29 (**-8.16**) | 13.1/4.9, 12.7/4.6, 12.8/4.6 | 7.5 .. 8.2 / 0.002 |
| fly | 11.44/4.37, 11.37/3.97, 11.37/4.03 (**-7.34**) | 13.0/6.5, 12.9/5.4, 12.8/5.5 | 7.5 .. 7.7 / 0.83 .. 1.09 |
| spin | 11.80/11.86, 11.59/11.77, 11.54/11.76 (+0.18) | 13.3/13.4, 12.9/13.1, 12.9/13.1 | 7.4 .. 7.9 / 7.6 .. 7.8 |

So the cache pays where the shadow pass is heavy (GL: 7.5 ms of 11.5): a still frame costs 3.3 ms instead of 11.5, flying 4.0 .. 4.4.
`spin` (the camera turns on the spot) changes the cascade fit's basis every frame, so every cascade is drawn whole, as with
the cache off: no gain, +0.1 ms for the bookkeeping. D3D12, D3D11 and Vulkan show the same on scene d (their shadow pass is
~0.95 ms; spin costs +0.3 ms there).

**VRAM stats** (new on D3D12 / D3D11 / GL): `countersMedian` of the capture reads vramUsedMB / vramBudgetMB 406 / 11242 (D3D12 d),
440 / 11242 (D3D11 d), 549 / 11242 (Vulkan d, was there), 2271 / 12282 (GL a: `GL_NVX_gpu_memory_info`, the whole GPU's use, not
the process's, and the card's VRAM instead of an OS budget). Only NVIDIA exposes it on GL; elsewhere GL stays 0 / 0.

## Not done / not verified

- Foliage-cluster paths (a foliage layer whose mesh has a cluster DAG): the foliage witness sphere has none, so only the GPU foliage
  cull ran under validation; no DAG foliage on Windows yet.
- Item 3 of the step: GPU foliage cull, foliage cluster path, skinned clusters, cluster LOD (ExecuteIndirect with a GPU count) on
  D3D12 / D3D11 / GL 4.5; GpuSceneMirror upload on D3D12 / D3D11 / GL 4.3+ (pattern `VulkanRenderer::uploadGpuScene`);
  scene d on the Präsi palette; Vulkan on the Radeon iGPU (`VK_ERROR_FRAGMENTATION` at start).
- D3D11 with rects (needs a depth-writing copy pass or a debug layer to find out what the runtime did).
- Vulkan on the AMD iGPU, D3D12 / GL on the iGPU: not run. VRAM numbers on GL.
- The extractor's anchored cascade depth range (`RenderExtractor.cpp`) needed no change: D3D/GL use the same GL-clip matrices
  and `kD3DClipFix` is linear, and the A/B pictures above are the proof for D3D12, D3D11, GL.
- Windows CI: not waited for (dispatched, link in the Hive post). `test_cluster_build`'s "streamed pages under a small
  budget ... settle" case fails on Windows (`CHECK(left == 0)`, line 378, 1 in one of 6 rounds) and is step 16's.

## Files of the measurements

`docs/perf-audit/raw-gpu-driven-step20/`: `ab.py` (one editor run through `scripts/he_perf_capture.py`; `--perf` = no validation
layer, `--cap` / `--stop` / `--warmup` / `--tag` / `--env`), `sweep.py` + `abtable.py` + `ppmdiff.py` (picture A/B),
`perf.py run|table` (paired reps), `dump.py` (the `HE_DUMP_*` witnesses), `perf_before_hash_fix.md`, `perf_after_fix_*.md`,
`ab_after_tracking.md`, `results.csv`, `dump_results.csv`, `raw/*perf*.summary.json` (the perf runs). Not committed: `*.log` (git-ignored:
the sweep / chain logs and `raw/*.log`, the validation and debug-layer counts come from them; attached to topic 384 as
`step20_logs.zip`), the pictures (`img/`, 380 MB of PPM) and `raw/*.profile.json` (1.1 GB).

## Handoff

- **Topic / step:** 384, step 20 (PC catch-up) — **partial**, step stays open
- **Branch / commit:** `claude/project-thread-m36wtj` @ the tip of the branch (code: fcee10648; pushed: yes); earlier: d4d484675 (cache on D3D12/D3D11/GL 4.3+), f7405211e (step-16 MSVC fixes)
- **Done:** step-15 shadow cache runs on every Windows backend (Vulkan validated with the layer on, D3D12 new, D3D11 new in whole-layer mode, GL 4.3+ with `glCopyImageSubData`), pictures equal to the cache-off path; the cache's CPU tracking (20 ms at 100k casters, shared by all backends) cut to 2.9 ms; VRAM stats on D3D12/D3D11/GL.
- **Files touched:** `HorizonRendering/ShadowCache.{h,cpp}` (`keptMove`, `forEachView`, `finish(bool)`, `trackObjects` + `mixv`:132); `D3D12Renderer.cpp` (`shadowTransition`:1619, `copyShadowRect`:1633, `createShadowArray`:1722, shadow pass ~14850); `D3D11Renderer.cpp` (`createShadowArray`:1686, shadow pass ~8930); `OpenGLRenderer.cpp` (`CopyShadowRect`:13004, cache block ~13030, VRAM ~16946); `VulkanRenderer.cpp` (uses `keptMove`/`forEachView`); `ClusterArena.h`, `test_cluster_build.cpp` (MSVC); `tests/test_shadow_cache.cpp`.
- **Verified:** he_tests `*test_shadow_cache.cpp` 10 cases / 106 assertions pass (after the tracking rewrite); Vulkan 71 runs 0 validation errors (2 benign WARN each); D3D12 debug layer no error; picture A/B (off/off, on/on controls + 4 off/on pairs per cell) scenes a/b/d x still/fly/spin: Vulkan, D3D12, D3D11 <= 1 px over 8/255 (D3D12 scene a fly max 8), GL scenes a, b exact; after the tracking rewrite scene b only (`ab_after_tracking.md`): D3D12 and Vulkan fly + spin, GL fly, every cell 0/0/0 incl. controls, 0 validation errors; paired perf reps (3 each, interleaved) in the "Measured" section.
- **Not verified:** Metal (not buildable here; Metal keeps its own copy of the arithmetic); GL scene d and GL 4.1 / macOS (untouched); GL/D3D/Vulkan on the Radeon iGPU; the foliage-cluster path with a DAG mesh (the witness sphere has none); cache win on D3D12/D3D11/Vulkan (no scene with an expensive shadow pass on this machine; Präsi palette missing); Windows CI (dispatched after the push, not waited for; the run link is in the Hive post).
- **Decisions taken:** D3D11 draws a cascade whole or keeps it (`finish(false)`): its box-copy path gave wrong pictures in fly and the cause was not isolated (no engine D3D11 debug layer); `trackObjects` rewritten in shared code because the PC reps showed a 4x frame-time loss (CPU 8.5 -> 29 ms on scene d), not a Windows-only bug, semantics unchanged (marks the same boxes, new test); VRAM on GL = whole GPU via `GL_NVX_gpu_memory_info` (NVIDIA only).
- **Decisions suggested, not taken:** on a cheap-shadow scene the cache is a small net loss (scene d D3D12: frame 8.5 -> 11.3 ms CPU, GPU -0.7 .. +0.7): a runtime switch from the last `Shadow` GPU time against ~29 ns x casters of tracking; or dirty flags from the ECS instead of hashing every caster. Fix the two Vulkan WARNs (vertex attributes 1 and 2 not consumed by the depth pipelines) separately.
- **Pending (item 3 of the order, all open):** GPU foliage cull + foliage cluster path, skinned clusters, cluster LOD with an ExecuteIndirect count, `GpuSceneMirror` upload (pattern `VulkanRenderer::uploadGpuScene`) on D3D12 / D3D11 / GL 4.3+; Präsi palette on Windows; Vulkan on the Radeon iGPU (`VK_ERROR_FRAGMENTATION`); D3D11 rect copies; step 16's Windows test failure ("streamed pages under a small budget ... settle", `test_cluster_build.cpp:378`).
- **Traps:** a change to `ShadowCache.h` recompiles all five renderers (~4 min with `-j8`); perf captures must run without `HE_GPU_DEBUG` (any value, even 0, turns the layer on and distorts the timings), `ab.py --perf` does that; a fast backend loads the scene late in frames (`--warmup 1500`, `--stop 520` on GL); `ab.py`'s deploy is `F:\hw384t\deploy\Editor`, rebuilding overwrites it mid-run; never `Copy-Item` a saved .cpp back (keeps its mtime, ninja skips it).
- **Next steps:** 1. decide the cheap-shadow switch (`ShadowPageCache` or the renderers' `cacheOn`), measure on Präsi if available. 2. `GpuSceneMirror` upload on D3D12 (needs the structured buffer + `uploadGpuScene` equivalent), then cluster select + ExecuteIndirect. 3. D3D11 rect path with a depth-writing copy pass. 4. Re-run `perf.py` after any change to `trackObjects`/`mixv` (the `D3D12::ShadowCache` scope must stay ~3 ms at 100k).
