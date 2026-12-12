# GPU-driven rendering, step 2: capability query and baseline (2026-12-11)

Hive topic 384, step 2 (id 2172). Analysis: `docs/gpu-driven-analyse-2026-12-08.md`.
Branch `claude/project-thread-m36wtj` from `origin/release/0.9.0`.

## What changed

- `HE::GpuDrivenCaps` (`src/HE_Core/include/Renderer/GpuDrivenCaps.h`): compute, indirect draw,
  multi-draw indirect, indirect count, 64-bit atomics (buffer / image), bindless, mesh shader,
  unified memory, CPU-visible VRAM, memory budget. The tier follows from the flags:
  **Full** (mesh shader + 64-bit atomics + bindless), **Compute+Indirect**, **CPU**.
  `IRenderer::GetGpuDrivenCaps()` returns it; `Application` logs it once after `Initialize()`.
- Each backend fills it from real queries:
  Metal (GPU families, argument-buffer tier, `hasUnifiedMemory`, `recommendedMaxWorkingSetSize`),
  Vulkan (`VkPhysicalDeviceFeatures2` + 1.2 features, `VK_EXT_shader_image_atomic_int64`,
  `VK_EXT_mesh_shader`, memory types for ReBAR), D3D12 (`CheckFeatureSupport`: shader model 6.6,
  OPTIONS/7/9/11, ARCHITECTURE), D3D11 (feature level 11_0), OpenGL (version + extension list).
  Software stays all false (it draws UI only: `SoftwareRaster.h` says so in its header).
- **Vulkan 1.3 is required** (decision 2026-12-08): a loader or device below 1.3 throws in
  `createInstance` / `pickPhysicalDevice`, like a machine without a Vulkan GPU. `synchronization2`
  is taken as a core feature (no `VK_KHR_synchronization2`, no `VK_KHR_format_feature_flags2`).
- Metal fills `FrameGpuStats::vramUsedMB/vramBudgetMB` (`currentAllocatedSize` against the
  recommended working set); it was 0 before.
- `scripts/he_perf_capture.py` appends one row per run to `<out>/runs.csv` (CPU ms per extract
  phase, GPU ms per pass, draws, tris, visible, VRAM, mesh upload bytes).
- `scripts/perf/gen_reference_world.py --palette <scene> --override-share F` deals out a project's
  real (mesh, material) pairs and gives a share of the props a per-entity `paramOverride`.
- `tests/test_gpu_driven_caps.cpp`: tier rules, log line, `sizeof(RenderObject) <= 320`
  (280 B with Apple clang on this branch; the analysis' 312 B was another branch).

## Tiers seen on this Mac (Apple M5)

| Backend | Tier | Flags |
|---|---|---|
| Metal | Full | compute indirect multi-draw indirect-count int64-atomics-buffer int64-atomics-image bindless mesh-shader unified-memory cpu-visible-vram budget=18186MB |
| Vulkan (MoltenVK 1.4.1, device reports 1.3.334) | Compute+Indirect | compute indirect multi-draw bindless unified-memory cpu-visible-vram budget=24576MB |
| OpenGL (macOS 4.1) | CPU | none |

D3D12, D3D11, Vulkan and GL 4.6 on the RTX 4070 PC are not measured yet (see Handoff).

## Stress scenes

Generated with the commands below against a copy of the Präsi project (28 meshes, 43 materials),
captured with `scripts/he_perf_capture.py --cam 0,25,90,0,-0.25 --warmup 300 --frames 300 --no-counters`
(per-pass GPU: `--detailed --frames 100/150`), 2840x1528, vsync off, display awake (`caffeinate -u`).

- (a) 1 Mio. foliage instances: `--count 0 --foliage 1000000 --foliage-extent 1000`
- (b) 3000 props of the Präsi meshes on 300 m: `--count 3000 --extent 300 --palette <Präsi StartupScene>`
- (d) 100k mesh entities, 100 groups, 25 % with a paramOverride: `--count 100000 --extent 1500 --groups 100 --palette <Präsi StartupScene> --override-share 0.25`
- (c) world trip with cell streaming: not built here. It needs a camera path, which
  `he_perf_capture.py` does not have; step 16 (cluster streaming) is the first step measured on it.

All with `--template docs/perf-audit/scenes/landscape_noclouds.hescene`.

## Baseline, before and after this step (Metal, M5)

Two runs each, alternating before/after. **Condition:** another HorizonEditor
(`~/VSCode/HorizonEngine-0.9`, not started by this work) held the GPU at 92-99 % during all runs;
absolute numbers are therefore pessimistic, the before/after comparison was taken under the same load.

| Run | fps | CPU ms p50 | GPU ms p50 | draws | visible/total | tris | Extract::meshes ms |
|---|---|---|---|---|---|---|---|
| d before 1 / 2 | 2.68 / 2.65 | 368 / 382 | 381 / 381 | 45 499 / 51 238 | 88 895 / 100 000 of 100 000 | 4.7 M / 5.3 M | 6.34 / 6.19 |
| d after 1 / 2 | 2.53 / 2.64 | 399 / 383 | 403 / 383 | 48 780 / 51 287 | 95 298 / 100 000 of 100 000 | 5.1 M / 5.3 M | 6.28 / 6.14 |
| a before 1 / 2 | 47.4 / 54.7 | 21.0 / 18.0 | 23.9 / 21.0 | 17 | 1024 of 1024 clusters | 1.26 M | 0.00 |
| a after 1 / 2 | 50.3 / 54.6 | 19.6 / 17.7 | 22.9 / 21.0 | 17 | 1024 of 1024 clusters | 1.26 M | 0.00 |
| b before 1 / 2 | 64.7 / 67.6 | 15.7 / 14.6 | 18.7 / 18.0 | 1195 / 1180 | 3000 of 3000 | 1.59 M | 1.03 / 0.21 |
| b after 1 / 2 | 65.9 / 65.4 | 15.6 / 15.4 | 18.5 / 18.6 | 1183 / 1179 | 3000 of 3000 | 1.59 M | 0.20 / 1.01 |

The step changes no drawing: before and after agree within the run-to-run spread (the first d run
of each still had meshes streaming in, visible 89k/95k). Pixel check: `he_shot.py SECTIONTEST=1`
before vs after, Metal max difference 1/255 (control: same build twice, 3/255), OpenGL 0.

GPU per pass (detailed capture, after): **scene d** SSAO pre-pass 184.5 ms, G-buffer 186.6 ms,
Bloom 3.2 ms, Scene 0.7 ms, Shadow 0.1 ms. **Scene a** SSAO 7.7 ms, G-buffer 7.7 ms, Bloom 3.0 ms.
Metal VRAM after: d 1.19 GB, a 1.47 GB, b 1.10 GB of an 18.2 GB budget.

What this says for the next steps: with 100k entities the frame is GPU-bound in the two passes that
draw every object (SSAO pre-pass and G-buffer, ~51k draws each); `Metal::NextDrawable` waits 338 ms
for it. CPU-side extraction is 6 ms (`Extract::meshes`). The win of GPU culling + indirect draw
(step 7) is in those two passes; step 4/5 make the data for it.

Raw data: `docs/perf-audit/raw-gpu-driven-step2/` (`runs.csv`, one `*.summary.json` per run).

## Handoff

- **Topic / step:** 384, step 2 of 18 (Hive id 2172)
- **Branch / commit:** `claude/project-thread-m36wtj` (pushed)
- **Done:** every backend reports what a GPU-driven frame can use, the log names the tier; Vulkan
  needs 1.3; Metal reports its GPU memory per frame; CSV and stress scenes for the baseline exist,
  baseline measured on Metal.
- **Files touched:** `src/HE_Core/include/Renderer/GpuDrivenCaps.h` (new), `IRenderer.h`
  (`GetGpuDrivenCaps`, `m_gpuDriven`), `Application.cpp` (log), `MetalRenderer.mm` (after
  `m_adapterInfo.vramMB`, and `GetFrameGpuStats`), `VulkanRenderer.cpp` (`queryGpuDrivenCaps`,
  `createInstance` 1.3, sync2), `D3D12Renderer.cpp` / `D3D11Renderer.cpp` (after `logAdapter`),
  `OpenGLRenderer.cpp` (extension loop), `scripts/he_perf_capture.py` (`append_csv`),
  `scripts/perf/gen_reference_world.py` (`--palette`, `--override-share`).
- **Verified:** Release build of HorizonEditor + he_tests (Apple clang, Vulkan via MoltenVK built);
  `he_tests --source-file='*test_gpu_driven_caps*'` 4/4; editor runs on Metal, Vulkan (MoltenVK,
  1.3 device) and OpenGL with the tier lines above; pixel A/B as above; perf A/B as above.
- **Not verified:** D3D12 and D3D11 code compiles only in Windows CI; their tier lines, Vulkan on
  the RTX 4070 / Linux, and GL 4.6 need the PC (Windows steps stay open). The lavapipe CI job must
  show that Mesa's lavapipe reports 1.3 (Ubuntu 24.04 Mesa does).
- **Decisions taken:** caps as a base-class member with its own accessor (like `GetAdapterInfo`)
  instead of six `GetCapabilities` edits; D3D12 ReBAR (OPTIONS16) not asked (CI SDK), marked
  `shortcut:`; RenderObject size as an upper bound, not an equality (MSVC/libstdc++ differ).
- **Pending in step 2:** CSV runs for D3D12, D3D11, Vulkan, GL 4.6 on the PC
  (`he_perf_capture.py --rhi <X>` with the same scenes); scene (c) with step 16.
- **Traps:** zsh does not split `${3:+--editor $3}` into two words (use an array); a capture
  right after another can quit early without a dump (seen once, rerun was fine); the template's
  old landscape is converted and the scene saved by the editor on first open (harmless, logged).
- **Next steps:** 1. Step 3 reversed-Z, per backend opt-in, Metal first (`ClipSpace.h`, the
  `k*ClipFix` matrices, every depth reader listed in the Hive step). 2. Step 4 GPU instance buffer.
