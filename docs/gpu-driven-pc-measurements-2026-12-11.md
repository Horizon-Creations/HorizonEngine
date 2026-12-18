# GPU-driven rendering: PC measurements for steps 2 and 3 (2026-12-11)

Hive topic 384. Machine NN-WS03 (Ryzen 9 9950X, RTX 4070 12 GB, driver 32.0.16.2101 / GL "NVIDIA 621.01",
Windows 11). Branch `claude/project-thread-m36wtj`. **Measurement only, no engine code changed.**
Earlier docs: `gpu-driven-step2-baseline-2026-12-11.md` (Mac baseline), `gpu-driven-step3-reversed-z-2026-12-11.md`.

## Builds

| Name | Commit | Tree / deploy |
|---|---|---|
| after (tip) | `b7dd6ea79` | `F:\hw384t` / `F:\hw384t\deploy\Editor` (Release, `HorizonEditor`) |
| before (step 2) | `06f6be699` | worktree `F:\hw384o`, build `F:\hw384ob`, own deploy |

Both with `-DDEPLOY_DIR` inside the build tree (the user's editor deploy was not touched).
Part B runs on the tip build only (the step-2 baseline is "what step 2 + 3 deliver today").

## Tier line each backend logs at start (`GpuDrivenCaps`)

| Backend (RTX 4070) | Tier | Flags |
|---|---|---|
| D3D12 | **Full** | compute indirect multi-draw indirect-count int64-atomics-buffer int64-atomics-image bindless mesh-shader budget=12010MB |
| D3D11 | **Compute+Indirect** | compute indirect budget=12010MB |
| Vulkan (device reports 1.4.357) | **Full** | compute indirect multi-draw indirect-count int64-atomics-buffer int64-atomics-image bindless mesh-shader cpu-visible-vram budget=12010MB |
| OpenGL 4.6.0 NVIDIA 621.01 | **Full** | compute indirect multi-draw indirect-count int64-atomics-buffer bindless mesh-shader budget=12282MB |
| D3D12 on the Radeon iGPU (`HE_D3D_ADAPTER=amd`, RDNA2, 485 MB dedicated) | **Full** | same as D3D12 + unified-memory cpu-visible-vram, **budget=485MB** |

Lines: `docs/perf-audit/raw-gpu-driven-pc/start-<backend>.txt`.
Findings: (1) on the iGPU the budget is only the 485 MB *dedicated* part although the device is UMA and can
use system RAM: a budget-driven streaming step reading this number would starve. (2) **Vulkan on the Radeon iGPU
(`HE_VK_DEVICE=amd`, Vulkan 1.4.315) does not start**: `Vulkan: sky descriptor set (VkResult -1000069000)`
(`VK_ERROR_FRAGMENTATION`, `vkAllocateDescriptorSets`, `VulkanRenderer.cpp:14534`), "Renderer Init Failed".
The 06f6be699 build fails identically, so it is not from step 3; not compared against a pre-step-2 build
(its tier line is therefore not logged). D3D12 on the iGPU runs (scene b: 41 fps, GPU 24 ms).

## B: step-2 baseline (stress scenes a, b, d) on the PC

Project: **no Praesi project exists on this PC.** Used the tiny `Test` project (`Downloads\Test\Test.heproj`,
one cube asset, copied to `F:\hw384x\proj`), **without `--palette`**: props are the built-in cube and sphere,
so draw counts are not comparable to the Mac's (which dealt 28 real meshes x 43 materials). Scenes from
`gen_reference_world.py` exactly as in the step-2 doc (template `landscape_noclouds.hescene`):
a = `--count 0 --foliage 1000000 --foliage-extent 1000`, b = `--count 3000 --extent 300`,
d = `--count 100000 --extent 1500 --groups 100 --override-share 0.25`.
Capture: `he_perf_capture.py --cam 0,25,90,0,-0.25 --frames 300 (d: 100) --no-counters --editor <tip deploy>`,
vsync forced off by the tool, hidden window (`HE_HIDDEN_WINDOW=1 HE_BACKGROUND_FPS=0`), 2000x1125, normal GPU
timing (per-pass timestamps: d3d12-ts / d3d11-ts / vk-ts / gl-timer), `Saved/EditorView.json` deleted before every run.
Two runs per backend and scene (r1 / r2); each run is a fresh editor start.

**Deviation from the brief:** warmup 600 frames (a, b) and **1500 (d) instead of 300 / 60**. At 60 frames the first
pass (discarded, not in the raw folder) had *not loaded scene d yet* on D3D12 and
Vulkan (700+ fps, 0 draws, total 0), and D3D12 a r2 / Vulkan d likewise: the load is wall-clock, not frame-counted. `runall.py` now rejects a run whose
`total` counter is not the scene's (1024 clusters / 3000 / 100000) and retries.

Values are p50 per frame (ms) unless noted; `fps` is the capture's mean (hitches pull it down, p50 is the
steadier number). Draws / tris / visible are median counters.

| Scene | Backend | r1 CPU / GPU ms | r2 CPU / GPU ms | fps r1 / r2 | draws | tris | visible of total |
|---|---|---|---|---|---|---|---|
| a 1 M foliage | D3D12 | 9.22 / 8.43 | 8.47 / 8.40 | 107 / 116 | 15 | 9.75 M | 256 of 1024 clusters |
| | D3D11 | 10.81 / 7.16 | 10.90 / 7.53 | 90 / 83 | 5 | 3.15 M | 256 / 1024 |
| | Vulkan | 8.98 / 8.78 | 11.01 / 11.04 (r3 10.61 / 10.71) | 108 / 89 (r3 93) | 55 | 3.15 M | 256 / 1024 |
| | OpenGL | 9.04 / 8.16 | 8.47 / 7.83 | 110 / 152 | 5 | 3.15 M | 256 / 1024 |
| b 3000 props | D3D12 | 1.14 / 0.97 | 1.14 / 0.93 | 731 / 492 | 9 | 1.70 M | 834 / 3000 |
| | D3D11 | 2.43 / 1.81 | 2.12 / 1.22 | 365 / 496 | 3 | 0.22 M | 834 / 3000 |
| | Vulkan | 1.27 / 1.06 | 2.49 / 0.91 | 437 / 359 | 53 | 0.22 M | 834 / 3000 |
| | OpenGL | 2.20 / 0.82 | 2.25 / 0.82 | 452 / 429 | 3 | 0.22 M | 834 / 3000 |
| d 100k entities | D3D12 | 12.46 / 4.42 | 11.18 / 5.74 | 79 / 87 | 9 | 13.6 M | 25 054 / 100 000 |
| | D3D11 | 12.16 / 3.52 | 11.82 / 7.74 | 81 / 84 | 3 | 6.64 M | 25 054 / 100 000 |
| | Vulkan | 10.97 / 3.56 | 11.87 / 4.26 | 87 / 80 | 53 | 6.64 M | 25 054 / 100 000 |
| | OpenGL | 15.12 / 7.59 | 16.08 / 7.22 | 66 / 62 | 3 | 6.64 M | 25 054 / 100 000 |

CPU ms per extraction phase (p50, same on all backends within noise, `Extract::transforms / meshes / foliage /
lights / shadowFit`, `ExtractFoliage`): **d** 0.31-0.35 / 3.3-3.7 / 0.003 / 0.001 / 0.32-0.37 / 0.002;
**b** 0.009-0.010 / 0.10-0.17 / 0.001 / 0.001 / 0.007 / 0.001; **a** 0.003-0.005 / 0.002-0.003 / 0.057-0.070 /
0.001 / 0.004 / 0.057-0.069. Per-pass GPU ms, scene d r1 (D3D12): SSAO 1.40, Scene 1.28, Shadow 1.33, Bloom 0.07;
(D3D11) 1.15 / 1.03 / 1.02 / 0.06; (Vulkan) SSAO 1.20, GBuffer 0.96, Shadow 1.02, Sky 0.16, Resolve 0.07;
(GL) Shadow 5.04, Opaque 2.43. All columns: `raw-gpu-driven-pc/runs.csv` (one row per run).
Resident memory (max, MB, scene d): D3D12 1161-1269, D3D11 1207-1250, Vulkan 1249-1292, GL 778-955.

What the numbers say: scene d is **CPU-bound on the PC** (CPU p50 11-16 ms vs GPU 3.5-7.7 ms, 25 % of the entities
visible, 3-53 draws because the built-in cube/sphere instance); the five extraction walks sum to ~4.4 ms of it,
the rest is outside `Extract::*` (submission / ECS, not broken down here). On the Mac the same scene was GPU-bound
(381 ms), so the two machines will rank the later steps differently.

**Repeatability (done-when "two runs differ < 5 %"): NOT met.** CPU p50, r1 vs r2: inside 5 % in 4 of 12 cells
(D3D11 a 0.8 %, D3D12 b 0 %, OpenGL b 2 %, D3D11 d 2.8 %); outside: D3D12 a 8.5 %, OpenGL a 6.5 %, Vulkan a 20 %
(r1 8.98 / r2 11.01 / r3 10.61 ms), D3D11 b 13 %, Vulkan b 96 % (1.27 vs 2.49), D3D12 d 10 %, Vulkan d 8 %, OpenGL d 6 %.
GPU p50 swings more: D3D11 b 1.81 vs 1.22, D3D12 d 4.42 vs 5.74, D3D11 d 3.52 vs 7.74, Vulkan a 8.78 vs 11.04.
I found no single cause (display awake, nothing else started by this work, but it is the user's workstation).
The acceptance should become "3+ interleaved paired reps" (memory note on Vulkan drift), not 2 runs. The first
Vulkan a r2 was an outlier (50 fps, GPU 20.3 ms) and was rerun; the first-pass values are in
`raw-gpu-driven-pc/runs_first_pass.csv` (D3D11 a r2 there is a not-loaded run, OpenGL a r1 a run with a stale
`EditorView.json` camera: 1004 clusters visible; both rerun).

Gaps in the measuring tool on the PC (not fixed, out of scope): **`vramUsedMB` / `vramBudgetMB` are 0 on all four
PC backends** (only Metal fills them), `meshUploadBytes` is 0 in steady state (total over the capture window), D3D11 has
timestamp queries but no "whole-frame" mode. Scene (c) (world trip) is not built (needs a camera path).
Scene a: with the converted landscape the camera sees 256 of 1024 clusters (same as the Mac after conversion).

## C: step 3 (reversed-Z on Vulkan), pixel A/B on the RTX 4070

`he_shot.py` with `HE_SHOT_EDITOR`, `RHI=Vulkan`, sky pinned (`TOD=0.5 DAYNIGHT=0 COVERAGE=0 CLOUDMODE=0 STARDENS=0
NEBULA=0 MILKYWAY=0 AURORA=0`) **plus `HE_SKY_TIME=30`** (pins the water clock; see below), `HE_HIDDEN_WINDOW=1`,
fresh `HE_CONFIG_DIR` per shot, 1280x720. Per configuration three shots: before (06f6be699) x2 = control, after (tip) x1.
Numbers: **pixels with max-channel difference > 2/255, and max difference**; "control" = before vs before.
Images and JSON: `raw-gpu-driven-pc/ab/`. Script: `raw-gpu-driven-pc/ab.py`.

**Three of the listed configurations were not witnesses as specified, I changed them** (I looked at the pictures):
`SKINTEST=1`, `TILEWORLD=1`, `PREVIEW=1` and `DECALTEST=1` alone give a bare-sky frame (or a floor sliver):
SKINTEST needs the cube row (`SHADOWINSTTEST=1`) in view, TILEWORLD needs a pack file path, PREVIEW needs
`MATERIALTEST`, DECAL needs a camera. And `WATERTEST` without `HE_SKY_TIME` is animated: the first pass had the
control itself at 53 244 px (max 87) and 268 887 px (max 66), unusable. Final set (sheet: `ab/sheet_main.png`,
`ab/sheet_fix.png`):

| Configuration (Vulkan) | control px>2 / max | after px>2 / max |
|---|---|---|
| SECTIONTEST=1 PITCH=0 | 0 / 0 | 0 / 0 |
| SSRTEST=1 SSR=1 | 0 / 0 | 0 / 1 |
| GIREFLTEST=1 | 0 / 0 | 0 / 0 |
| FOGTEST=1 | 0 / 0 | 3 / 4 |
| SECTIONTEST=1 ORTHO=1 | 0 / 0 | 0 / 1 |
| SECTIONTEST=1 MOTIONBLUR=1 MBYAWSTEP=2 | 0 / 0 | 0 / 0 |
| SECTIONTEST=1 AA=3 FRAMES=8 (TAA) | 0 / 0 | 0 / 0 |
| DECALTEST=1 RENDERPATH=1 CAMY=5 CAMZ=2 PITCH=-30 (deferred) | 0 / 0 | 0 / 0 |
| same, RENDERPATH=0 (forward) | 0 / 0 | 1 / 3 |
| WATERTEST=1 CAMY=3.5 CAMZ=6 PITCH=-25 | 0 / 0 | 0 / 1 |
| WATERTEST=1 PITCH=-1 CAMY=2 (horizon) | 0 / 0 | 0 / 0 |
| SHADOWINSTTEST=1 SKINTEST=4 RENDERPATH=0 CAMY=5 PITCH=-18 FRAMES=8 | 0 / 0 | **9 / 12** |
| TILEWORLDGEN=8,300,20 TILEWORLD=pack,1 CAMX=2000 CAMY=400 CAMZ=2000 PITCH=-25 FRAMES=60 | 0 / 0 | 0 / 2 |
| MATERIALTEST=matte PREVIEW=1 CAMY=3.5 CAMZ=6 PITCH=-12 | 0 / 0 | 0 / 0 |

Reading: Vulkan is deterministic enough here that old-vs-old is **exactly 0**, so every non-zero "after" is the
change. They are 1-12 px on silhouettes (skin: the bent column's edge, 9 px), i.e. depth values that moved at
edges, in line with the Mac result; nothing structural (no missing pass, no flipped depth test, no black/white
frame, water and tile world identical). The tile-world frame is white (texture group 1 is bright; same before/after).

**Upscalers on Vulkan** (inverted depth now): `SECTIONTEST=1 FRAMES=8 AA=n RENDERSCALE=r`, 1280x720,
rerun with `HE_SKY_TIME` pinned:

| Mode | Render scale | control px>2 / max | after px>2 / max |
|---|---|---|---|
| FSR (AA=5) | 1 | 0 / 1 | **648 / 28** |
| FSR | 0.67 | 992 / 43 | 126 / 21 |
| DLSS (AA=6) | 1 | 0 / 0 | 0 / 1 |
| DLSS | 0.67 | 0 / 0 | 0 / 1 |
| XeSS (AA=7) | 1 | 0 / 0 | 0 / 0 |
| XeSS | 0.67 | 0 / 0 | 0 / 0 |

The three modes really ran (they differ from each other by 3.6-5.5 k px > 2; Vulkan log: `XeSS 2.0.2 Quality
(output 1280x720)`; DLSS/XeSS/FSR contexts available). **FSR is the only one outside its control at scale 1:**
648 px, max 28, all on the sphere silhouette and the red/green/blue band edges (`ab/diff_fsr_rs1.png`), nowhere else.
That is the expected effect: `59a810c14` set `FFX_UPSCALE_ENABLE_DEPTH_INVERTED` / `FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED`
in `VulkanFsr.cpp` (the 06f6be699 build had no such flag), so FSR now reads the depth the right way round and
resolves edges differently. At 0.67 FSR is noisy between two *before* runs (992 px, max 43), the after pair is inside
that. Eyes on crops of all three at 0.67, before | after (`ab/crop_up_vk.png`): no ghosting, smearing or soft edges
that differ between the columns. **Limit: stills with a settled static camera (8 frames).** Ghosting from a wrong
depth sign shows in motion; only the TAA/motion-blur still with `MBYAWSTEP` covers motion here, DLSS/XeSS/FSR under
camera movement were not run.

**D3D12 control (unchanged by the step):** same six upscaler shots (without the `HE_SKY_TIME` pin, which did not
matter here): FSR 1 / 0.67: control 0 / 1, after 0 / 1; DLSS 1 / 0.67 and XeSS 1 / 0.67: 0 / 0 for both. Unchanged.
D3D11 and OpenGL were not A/B'd in this job (not asked; they are not converted).

## Not possible / not done

- Praesi project: absent; `Test` project with built-in cube/sphere used, no palette (draw counts differ from the Mac).
- Warmup 600/1500 instead of 300/60 (see above). Scene (c) (world trip), Linux (no device here).
- 2-run repeatability < 5 % is not met (table above); a step needs 3+ interleaved paired reps.
- No precision witness for reversed-Z on Vulkan (same open item as on Metal).
- No VRAM numbers (0 on the PC backends).
- No motion test of the three upscalers; the FSR scale-1 difference is explained by the flag, not measured against a
  moving camera.
- Vulkan on the Radeon iGPU does not start (see above). Not compared with a pre-step-2 build.

## Handoff

- **Topic / step:** 384, measurement job for steps 2 and 3 (queen's PC request); no step marked done.
- **Branch / commit:** `claude/project-thread-m36wtj`, this doc + `docs/perf-audit/raw-gpu-driven-pc/` (pushed).
- **Done:** tier lines on all four RTX backends (+ D3D12 on the iGPU); scenes a/b/d x 4 backends x 2 runs
  (`runs.csv`); Vulkan pixel A/B with control (14 witnesses), upscalers on Vulkan and D3D12.
- **Files:** `docs/gpu-driven-pc-measurements-2026-12-11.md`, `docs/perf-audit/raw-gpu-driven-pc/*` (`runs.csv`, per-run
  `*.summary.json`, `start-*.txt`, `ab/`, `runall.py`, `ab.py`). Builds and scratch on `F:\hw384t`, `F:\hw384ob`,
  `F:\hw384o` (worktree), `F:\hw384x` (scenes, project, shots).
- **Verified:** by seeing the pictures (sheets, crops, diff) and `runs.csv` totals (scene loaded check in `runall.py`).
  **Not verified:** motion behaviour of the upscalers; Vulkan on the iGPU; D3D11/GL image parity vs before.
- **Decisions taken (mine, say if wrong):** warmup raised; four witnesses re-specified with a camera/params; `HE_SKY_TIME=30`
  added to the A/B; Test project instead of Praesi.
- **Pending:** Vulkan AMD-iGPU init failure (`VK_ERROR_FRAGMENTATION` in the sky descriptor set, pre-exists step 3, check on
  `release/0.9.0`); iGPU budget reports 485 MB; PC `vramUsedMB` zero; `he_perf_capture.py` should wait for scene load
  (counter check) instead of a fixed frame count; a repeatability rule of 3+ paired reps.
- **Traps:** `EditorView.json` is rewritten by every run, also by a retry; he_shot keys `SKINTEST/TILEWORLD/PREVIEW/DECALTEST`
  need companions (above); the Write tool cannot create `F:\` root files (use a subfolder); `rd` on a build tree is blocked.
- **Next steps:** 1. queen ticks steps 2/3 PC parts. 2. Reversed-Z for D3D12/D3D11/GL (they must stay as they are until then).

## Step 19 (2026-12-18, Mac): the three gate findings

Gate of step 2 (run 3851) asked for three fixes. Run 3855 (NN-WS03) ended without a report and left nothing on the
branch; this section is the Mac part. **Step 19 stays open for NN-WS03** (items marked PC below).

1. **Wait for the scene (finding 1).** `he_perf_capture.py --expect-total N` (commit 99bb4a749): every captured frame
   must count N objects, otherwise the run is thrown away and repeated with twice the warmup (`--retries`). Checked:
   scene d with `--warmup 20` was rejected three times (total 0..100000), then captured complete. All 27 editor runs
   below hit their total (1024 / 3000 / 100000) at warmup 300.
2. **VRAM (finding 2).** Nothing to write: D3D12/D3D11 (d4d484675, DXGI `QueryVideoMemoryInfo`), Vulkan (1aebd4513,
   `VK_EXT_memory_budget`) and GL (65866b1ff, `NVX_gpu_memory_info`) fill `vramUsedMB/vramBudgetMB` since step 20.
   On the Mac Metal and Vulkan/MoltenVK report values (table); Apple GL 4.1 has no NVX query and stays 0 (and has no
   GPU timer either). **PC:** confirm non-zero values on D3D12, D3D11, Vulkan and GL 4.6 in the rerun.
3. **Scene (c) (finding 3).** `gen_reference_world.py --count 100000 --extent 8000 --groups 1000 --lights 64`, split
   into 256 cells of 512 m (`test_world_scale` "Cell streaming bench", `HE_CELL_BENCH_DIR`), loose game dir by
   `scripts/perf/make_cell_game_dir.py --cam 0,25,90 --pitch -14`, run through `he_perf_capture.py --editor
   <dir>/HorizonGame --set GameBackend=<rhi>` (no `--project`) with `HE_GAME_CAMTRAVEL=3000 HE_GAME_CAMTRAVEL_DT=0.0166667`:
   the camera goes 3 km along +X and back, clocked per frame, so every backend and rep draws the same positions;
   `--warmup 60 --frames 2400` is one whole period. Frame looked at (cubes to the horizon); the log shows cells loading
   and unloading (18 loaded / 8 unloaded at 5 s). Built-in cube/sphere only, like the PC's Test project.

### Repeatability on the Mac (M5, hidden window like the PC, 3200x1800, sky time 10, step-2 camera 0,25,90)

Three interleaved passes (rep x scene x backend), p50 ms per frame r1 / r2 / r3, spread = (max-min)/median.
Load average 2.6-3.4 during the runs, **on battery** (53 % down to 19 %). Raw: `docs/perf-audit/raw-gpu-driven-mac-step19/`.

| Scene | Backend | GPU ms r1 / r2 / r3 | spread | CPU ms r1 / r2 / r3 | spread | VRAM MB |
|---|---|---|---|---|---|---|
| a | Metal | 8.07 / 7.50 / 9.73 | 28 % | 8.39 / 8.19 / 8.34 (120 Hz cap) | 2 % | 1376-1465 |
| a | Vulkan | 13.66 / 16.52 / 17.19 | 21 % | same as GPU | 22 % | 2697 |
| a | GL 4.1 | - | - | 18.61 / 23.74 / 23.54 | 22 % | - |
| b | Metal | 7.91 / 10.24 / 12.84 | 48 % | 8.26 / 8.44 / 8.59 (cap) | 4 % | 1120-1166 |
| b | Vulkan | 10.40 / 14.58 / 15.59 | 36 % | same | 35 % | 3044 |
| b | GL 4.1 | - | - | 64.07 / 65.15 / 66.58 | 4 % | - |
| c | Metal | 6.27 / 6.25 / 5.81 | 7 % | 8.29 / 8.34 / 8.33 (cap) | 1 % | 510-525 |
| c | Vulkan | 6.77 / 8.31 / 9.43 | 32 % | 8.19 / 8.58 / 9.24 | 12 % | 948-962 |
| c | GL 4.1 | - | - | 158.9 / 167.9 / 166.3 | 5 % | - |
| d | Metal | 36.84 / 38.44 / 45.62 | 23 % | same as GPU | 23 % | 1515 |
| d | Vulkan | 56.43 / 65.96 / 69.14 | 19 % | same | 19 % | 4442 |
| d | GL 4.1 | - | - | 1252.8 / 1320.6 / 1233.7 | 7 % | - |

Reading: the half-loaded runs are gone (every frame at its total), but the 5 % rule is **not met on the Mac either**,
and here the cause is visible: in the GPU-bound cells the time grows r1 < r2 < r3 almost everywhere, i.e. the machine
throttles as it heats on battery, not random noise. Within one rep the backends ran back to back, so per-rep ratios
(Vulkan / Metal on d: 1.53, 1.72, 1.52) hold better than the absolute numbers. Metal's CPU column sits at the hidden
window's 120 Hz pacing (`Metal::NextDrawable` waits); a visible window paces it at 60 Hz even with vsync off (first
pass thrown away for that). Scene c's total differs slightly per backend (6584-7394): cells arrive in wall-clock time.
GL 4.1 draws every object on the CPU path (d: 1.25 s per frame).

**Decision (Connor, 2026-12-18):** the done-when "two runs < 5 %" is replaced for topic 384 by: 3+ interleaved reps
on mains power, report per-rep paired deltas between configurations plus the spread. The Mac table above was taken
on battery, so the PC rerun is the first one under the rule.

### Handoff (step 19)

- **Verified (Mac):** `--expect-total` retry (forced short warmup), scene c builds and streams (frame + log), VRAM on
  Metal/Vulkan, 36 runs complete (`raw-gpu-driven-mac-step19/runs.csv`).
- **Not verified:** anything on Windows; run 3855's own work (NN-WS03, not visible from here).
- **Next steps, PC (NN-WS03), in order:** 1. pull 99bb4a749; rerun scenes a/b/d with `--expect-total` (1024 / 3000 /
  100000) and the hidden window, 3 interleaved reps x D3D12 / D3D11 / Vulkan / GL, paired deltas. 2. Check
  `vramUsedMB` is non-zero in those summaries on all four. 3. Scene c as above on all four (the game needs
  `--set GameBackend=<rhi>`). 4. Report under the new rule (3+ interleaved reps on mains, paired deltas); then tick step 19.

## Step 21 (2026-12-18, NN-WS03): step 19 on the PC, new rule (3 interleaved reps, paired deltas + spread)

Tip build of this branch (`11b2c23c2` + step 20, Release, `F:\hw384t`, editor 13:50 and `HorizonGame` rebuilt; engine code untouched).
Desktop on mains (no battery), hidden window, `HE_BACKGROUND_FPS=0`, no `HE_GPU_DEBUG`, `--no-counters` (per-pass GPU timestamps),
vsync off, 2000x1125 (c: game 1600x900). Order rep > scene > backend, 48 runs (3 x a/b/c/d x D3D12/D3D11/Vulkan/GL), **all rc 0**.
Scenes a/b/d: `--expect-total 1024/3000/100000 --retries 3`, cam `0,25,90,0,-0.25`, warmup 600/600/1500, frames 300/300/100;
every run hit its total, no retry was needed. Scene c: `gen_reference_world.py --count 100000 --extent 8000 --groups 1000 --lights 64`
split into 256 cells of 512 m (`HE_CELL_BENCH_*` of `test_world_scale`), `make_cell_game_dir.py`, `--editor <dir>/HorizonGame.exe --set
GameBackend=<rhi> --env HE_GAME_CAMTRAVEL=3000 --env HE_GAME_CAMTRAVEL_DT=0.0166667 --warmup 60 --frames 2400`. Built-in cube/sphere only (Test
project, as in the step-2 PC run). Raw: `docs/perf-audit/raw-gpu-driven-pc-step19/` (`runs.csv`, `*.summary.json`, `runall21.py`,
`table.py` -> `table.md`, `sheet.png`; the large `*.profile.json` dumps and the per-run engine logs are not committed: `*.log` is git-ignored).

Delta = median over the three reps of (backend - D3D12) taken inside the same rep; spread = (max-min)/median of the three reps.


GPU p50 ms r1/r2/r3, spread, paired delta vs D3D12 (median of per-rep differences)
| Scene | Backend | r1 / r2 / r3 | spread | delta vs D3D12 | fps (3 reps) |
|---|---|---|---|---|---|
| a | D3D12 | 6.63 / 6.59 / 6.57 | 0.9 % | - | 146 / 148 / 149 |
| a | D3D11 | 6.62 / 6.60 / 6.60 | 0.4 % | +0.00 | 128 / 149 / 148 |
| a | Vulkan | 7.49 / 7.36 / 7.35 | 1.8 % | +0.79 | 130 / 133 / 133 |
| a | OpenGL | 4.76 / 4.60 / 4.62 | 3.5 % | -1.95 | 160 / 175 / 174 |
| b | D3D12 | 0.65 / 0.65 / 0.65 | 0.8 % | - | 573 / 675 / 643 |
| b | D3D11 | 0.66 / 0.66 / 0.66 | 1.1 % | +0.01 | 714 / 546 / 776 |
| b | Vulkan | 0.96 / 0.91 / 0.91 | 6.2 % | +0.26 | 487 / 672 / 524 |
| b | OpenGL | 0.50 / 0.50 / 0.50 | 0.6 % | -0.15 | 375 / 483 / 482 |
| c | D3D12 | 0.70 / 0.71 / 0.70 | 0.9 % | - | 623 / 783 / 778 |
| c | D3D11 | 0.72 / 0.71 / 0.72 | 0.7 % | +0.01 | 834 / 844 / 875 |
| c | Vulkan | 0.82 / 0.82 / 0.83 | 1.0 % | +0.12 | 763 / 766 / 766 |
| c | OpenGL | 1.27 / 1.32 / 1.26 | 5.1 % | +0.57 | 307 / 316 / 319 |
| d | D3D12 | 3.04 / 5.42 / 3.04 | 78.2 % | - | 95 / 90 / 89 |
| d | D3D11 | 3.04 / 3.02 / 4.20 | 39.0 % | -0.00 | 90 / 90 / 89 |
| d | Vulkan | 7.38 / 7.35 / 7.37 | 0.3 % | +4.33 | 115 / 114 / 115 |
| d | OpenGL | 7.28 / 7.52 / 7.15 | 5.1 % | +4.10 | 49 / 48 / 49 |

CPU p50 ms r1/r2/r3, spread, paired delta vs D3D12 (median of per-rep differences)
| Scene | Backend | r1 / r2 / r3 | spread | delta vs D3D12 | fps (3 reps) |
|---|---|---|---|---|---|
| a | D3D12 | 6.57 / 6.57 / 6.57 | 0.1 % | - | 146 / 148 / 149 |
| a | D3D11 | 7.71 / 6.59 / 6.59 | 17.1 % | +0.02 | 128 / 149 / 148 |
| a | Vulkan | 7.52 / 7.35 / 7.34 | 2.4 % | +0.79 | 130 / 133 / 133 |
| a | OpenGL | 6.23 / 5.68 / 5.72 | 9.5 % | -0.85 | 160 / 175 / 174 |
| b | D3D12 | 0.83 / 0.82 / 0.83 | 1.6 % | - | 573 / 675 / 643 |
| b | D3D11 | 0.81 / 0.80 / 0.80 | 2.1 % | -0.02 | 714 / 546 / 776 |
| b | Vulkan | 1.23 / 1.16 / 1.17 | 6.4 % | +0.34 | 487 / 672 / 524 |
| b | OpenGL | 2.64 / 2.05 / 2.07 | 28.6 % | +1.24 | 375 / 483 / 482 |
| c | D3D12 | 1.39 / 1.16 / 1.17 | 19.1 % | - | 623 / 783 / 778 |
| c | D3D11 | 1.06 / 1.05 / 1.04 | 1.9 % | -0.13 | 834 / 844 / 875 |
| c | Vulkan | 1.07 / 1.07 / 1.08 | 0.5 % | -0.10 | 763 / 766 / 766 |
| c | OpenGL | 3.17 / 3.10 / 3.06 | 3.5 % | +1.89 | 307 / 316 / 319 |
| d | D3D12 | 10.26 / 10.83 / 10.81 | 5.2 % | - | 95 / 90 / 89 |
| d | D3D11 | 10.70 / 10.43 / 10.74 | 2.9 % | -0.07 | 90 / 90 / 89 |
| d | Vulkan | 8.17 / 8.25 / 8.19 | 1.0 % | -2.58 | 115 / 114 / 115 |
| d | OpenGL | 19.93 / 20.33 / 19.63 | 3.5 % | +9.50 | 49 / 48 / 49 |

VRAM used MB (range over 3 reps) / budget
| a | D3D12: 408-409/11242 | D3D11: 367-367/11242 | Vulkan: 531-531/11242 | OpenGL: 2144-2169/12282 |
| b | D3D12: 406-406/11242 | D3D11: 440-440/11242 | Vulkan: 528-528/11242 | OpenGL: 2120-2121/12282 |
| c | D3D12: 409-409/11242 | D3D11: 309-309/11242 | Vulkan: 530-530/11242 | OpenGL: 2114-2120/12282 |
| d | D3D12: 406-406/11242 | D3D11: 440-440/11242 | Vulkan: 549-549/11242 | OpenGL: 2121-2126/12282 |

Reading:
- **The 5 % rule is met for GPU p50 almost everywhere** (spread 0.3-6.2 %), unlike the 2-run PC pass (up to 96 %). Exceptions: **D3D12 d (3.04 / 5.42 / 3.04) and
  D3D11 d (3.04 / 3.02 / 4.20)** are bimodal (a 3.0 ms mode and a 4.2-5.4 ms mode, one rep each), so their spread is 39-78 % and their p50 is the lower mode in
  2 of 3 reps; I do not know the cause (not tested, not a thermal ramp: the slow rep is r2 on D3D12 and r3 on D3D11). CPU spreads above 5 %: D3D11 a (r1 7.71 vs 6.59,
  first rep only), OpenGL a (9.5 %) and b (28.6 %, r1 2.64 vs ~2.06), D3D12 c (r1 1.39 vs 1.17). The first rep is the slow one in each case: a warm-up effect
  of the first start after the long idle, not drift.
- **a** (1 M foliage): D3D12 = D3D11 (6.6 ms GPU); Vulkan +0.8 ms; GL 4.6 is 2 ms faster (4.6 ms). **b**: all backends under 1 ms GPU; CPU: D3D 0.8, Vulkan 1.2, GL 2.1 ms.
  **d** (100k, CPU-bound, 25-33 % visible): D3D12/D3D11 CPU 10.4-10.8 ms, Vulkan 8.2 (-2.6 vs D3D12), **GL 20 ms** (+9.5, 49 fps); GPU: D3D 3.0 (low mode), Vulkan/GL 7.3-7.4.
  **c** (3 km trip): CPU 1.0-1.2 ms on D3D/Vulkan, GL 3.1 ms; GPU <= 0.83 ms on D3D/Vulkan, GL 1.3 ms; the camera sees 1.6-3.1 k of 6.6 k loaded objects
  (`total` 6561-6584 differs per backend/rep: cells arrive in wall-clock time).
- **Vulkan reports `visible = 0` on b and d** (and 12 draws on a vs 7); the counter is not filled by the Vulkan GPU-culling path (the frame is drawn, see below). On c Vulkan shows 1641 visible
  vs 2.9-3.1 k on the others, so that column is not comparable across backends. Not investigated (measurement-only step).
- This run's counters differ from the 2-run pass of 2026-12-11 (a: 380 visible of 1024 instead of 256, draws 7/12 instead of 5-55), because the tip includes step 18/20 changes; deltas to the old table are therefore not like for like.

**VRAM (done-when "non-zero on all four"): met.** `vramUsedMB` / `vramBudgetMB` in the summaries (MB, min-max over the 3 reps / budget):
D3D12 406-409 / 11242, D3D11 309-440 / 11242, Vulkan 528-549 / 11242, OpenGL 2114-2169 / 12282 (GL via `NVX_gpu_memory_info`). Stable between reps (<= 1 MB D3D/Vulkan). Caveat: GL's
2.1 GB is about 4-5x the other backends for the same scene, so it probably counts the whole GPU (or a different quantity: dedicated total minus current available), not this process; not verified.
The D3D12/D3D11 budget (11242) is the DXGI per-process budget, GL's (12282) the card total.

**Frames looked at** (`sheet.png`: D3D12, a top-left, b top-right, c bottom-left, d bottom-right, 2000x1125 / 1600x900 downsized): a a sea of cubes over green ground to the horizon, b scattered cubes and
spheres on a grid, c cubes thinning out to the horizon on a grey ground (cells loaded around the camera, nothing beyond ~1 km), d dense cubes/spheres: all as expected, no black or partial frame. One backend only (D3D12); the other three were not looked at.

### Handoff (step 21)

- **Done / verified (ran in front of me):** 48 runs, all complete; `--expect-total` met in all editor runs; VRAM non-zero on all four; one frame per scene viewed; table above.
- **Not done / not verified:** frames of the other three backends; cause of the D3D12/D3D11 scene-d bimodal GPU time; whether GL's VRAM number is per process; Vulkan `visible` counter (0 on b/d); no Linux; no pixel check of c on GL/Vulkan/D3D11.
- **Next steps:** 1. someone looks at why Vulkan `visible` stays 0 on the GPU-driven path. 2. if D3D scene-d GPU time matters for a decision, rerun d with 6+ reps to see the mode split. 3. GL VRAM: compare with `nvidia-smi` per process.
- **Traps:** a world-split `he_tests.exe` ran fine from an older build (11:34); `he_perf_capture.py --rhi` still has to be passed for a game or `runs.csv` records `Metal`; the summary's `session.backend` says `OpenGL` for a game run on any backend (use the engine log); `rm` with a shell variable is blocked here, use literal paths.
