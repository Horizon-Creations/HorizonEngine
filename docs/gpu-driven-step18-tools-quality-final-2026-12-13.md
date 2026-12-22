# GPU-driven step 18: tools, debug views, quality settings, final measurement

Topic 384, step 18. Mac backends (Metal, Vulkan via MoltenVK, GL 4.1); PC gaps are in Hive step 20.

## What a user gets now

| Piece | Where | Backends |
|---|---|---|
| Project setting **GPU-driven rendering** (`ProjectGraphics::gpuDriven`, config key `GpuDriven`) | Project Settings, Quality, "Asset detail" | Metal, Vulkan; ignored elsewhere |
| **Geometry detail** (`geometryDetailPx`, key `GeometryDetailPx`): the error in pixels a cluster cut may show | same page, in the quality presets: Low 4, Medium 2, High and Ultra 1 px | Metal, Vulkan |
| View modes **Clusters** and **Cluster LOD** (`IRenderer::ViewMode` 8 and 9, `HE_DUMP_VIEWMODE=clusters/clusterlod`) | viewport toolbar | Metal, Vulkan (static and skinned on Metal, static on Vulkan) |
| Cluster triangles in the stats card | viewport stats | Metal, Vulkan |
| Cluster DAG at import | static meshes (since step 11) and now skinned meshes, over 128 triangles with opaque materials | all (data) |

`IRenderer::GpuCullWanted()`, `ClusterLodWanted()` and `ClusterErrorPx()` read the setting; the environment variables
`HE_GPU_CULL`, `HE_CLUSTER_LOD` and `HE_CLUSTER_ERROR_PX` still win when set (witness runs). A project file saved as a
preset before `geometryDetailPx` existed reads its row's value and keeps its preset (test in `test_project_settings.cpp`).

Geometry detail, same view (`x17_many`, Metal): 1 px 218k triangles, 2 px 169k, 4 px 151k. 2 px vs 1 px: 141 px > 32
(silhouettes); 4 px looked at: the large sphere's silhouette is slightly flatter, no holes.

## CPU fallbacks

- **OpenGL 4.1 (macOS), OpenGL, D3D11, D3D12:** the setting is read but not used; they draw the CPU-culled path as
  before (per-object draws, mesh LODs). The cluster view modes show Lit there. PC ports of steps 4-17 are step 20.
- **Software backend:** draws no 3D scene; nothing to fall back to.
- A mesh without a DAG (cut-out or blended material, 128 triangles or fewer, a reimport not yet built) draws whole in
  the GPU-culled path, with its mesh LODs.

## Final measurement (editor, Metal and Vulkan, 2840x1528, vsync off, camera 0,25,90)

> **Correction 2026-12-14:** the camera of this table was NOT at 0,25,90. Since 2026-11-26 the editor restores the
> project's `Saved/EditorView.json` over the config view, so `he_perf_capture.py --cam` was ignored and every run here
> looked from (15106, 4.5, 15106), 15 km outside the field: all 100k objects pixel-sized, every DAG at its root. The
> numbers are a "everything far away" stress case, not a play view. Fixed (the script writes that file too); the
> measurement from inside the field is in `gpu-driven-playable-100k-2026-12-14.md`.

Scene d of step 2 (100k mesh entities, Präsi palette, 25 % with a paramOverride), its meshes' cluster DAGs built
(`asset_compiler --clusters`; the perf copy of the project dated from before the cluster build). `GpuDriven` off
vs. on through `--set`, warmup 300 frames, 120 measured, two rounds each. Raw data: `docs/perf-audit/raw-gpu-driven-step18/`.

| Backend | path | frame ms (CPU p50) | GPU ms p50 | draws | triangles | VRAM MB |
|---|---|---|---|---|---|---|
| Metal | CPU (off) | 263.8 / 263.9 | 263.6 / 263.6 | 50 025 | 528.8 M | 1374 |
| Metal | GPU-driven | 98.7 / 98.8 | 98.7 / 98.8 | 87 | 20.9 M | 1430 |
| Vulkan (MoltenVK) | CPU (off) | 313.4 / 311.0 | 313.5 / 311.1 | 50 009 | 528.8 M | 2444 |
| Vulkan (MoltenVK) | GPU-driven | 129.1 / 123.6 | 127.9 / 124.2 | 151 | 20.9 M | 4521 |
| OpenGL 4.1 | CPU only | 3886 (one run, 30 frames) | not timed | 49 956 | 528.8 M | n/a |

OpenGL ran hidden (`HE_HIDDEN_WINDOW=1`, 3200x1800): with a visible window and the display asleep its swap blocked at
frame 1 (two runs timed out, also scene b). Scene b on GL: 100.6 ms per frame.

Step 2's baseline of this scene was 2.65 fps (381 ms GPU) under a foreign GPU load; the CPU path now is 3.8-3.9 fps.
GPU-driven is 2.7x (Metal) and 2.5x (Vulkan) faster; both draw the same 20 931 027 triangles. Vulkan holds 2 GB more
(its index pool, 78 M indices). Picture (Metal, 1718x874 editor frame): GPU-driven vs CPU 1444 px > 32, in the far
band where the cluster cut and the mesh LOD levels differ; nothing missing in a look at both.

Found and fixed on the way: Metal's selection list overflowed by 52 076 clusters at this scene (not drawn, holes); it
now grows (`ClusterGpu::Sel::grow`, commit 1d0044a5e). The table's Metal rows are after the fix.

Not measured: scene a (1 M foliage instances). Through the editor perf project its converted scene draws no foliage
on either path (1 draw, 0 triangles, also with the CPU path), a test-setup fault of the converted template; step 8's
foliage numbers stand. Scene b (3000 props) sits at the 120 Hz display cap on Metal and Vulkan in both modes
(8.1 / 9.4 ms) and shows no difference. Triangle and visible counts of GPU-culled whole meshes are not counted on
the CPU (only the cluster cut is); the draws column counts indirect draws.

**Default:** on (`ProjectGraphics::gpuDriven = true`, `EditorConfig::GpuDriven`, `IRenderer::QualitySettings`), since
neither backend regressed.

## Handoff

- **Topic / step:** 384, step 18 of 18 (Hive id 2188); PC gaps stay in step 20 (id 2239).
- **Branch / commit:** `claude/project-thread-m36wtj` (pushed): b8798a15e views, 07beca80b settings, 362b0f729 skinned
  import + stats, 1d0044a5e Metal list growth, this commit default on + doc.
- **Done:** GPU-driven rendering is a project graphics setting, on by default (Metal, Vulkan); geometry detail is in
  the quality presets; cluster and LOD view modes; skinned meshes get a DAG at import; final measurement 2.5-2.7x on
  scene d.
- **Files touched:** `QualitySettings.h` (fields), `ProjectSettings.cpp` (`kPresetRows`, load backfill),
  `IRenderer.cpp` (`GpuCullWanted`/`ClusterLodWanted`/`ClusterErrorPx`), `ProjectSettingsPanel.cpp` (Asset detail
  rows), `SkeletalMeshImporter.cpp` (DAG), `MetalRenderer.h` (`Sel::grow`), both renderers' `GetFrameGpuStats`.
- **Verified:** he_tests full run 6938 of 6940 green before the last two fixes (project-settings UI row count, game-build-config fixture; both rerun green); `test_project_settings` (old preset file keeps its preset),
  `test_skeletalmeshimporter` (DAG over 128 triangles), `editor_help_audit --check`; exported game `x17_many` with an
  empty config draws the GPU path, pixel-equal (0 px) to the env-switch run, Metal and Vulkan without errors;
  setting vs env 0 px; perf table above, two rounds.
- **Not verified:** D3D11/D3D12/GL 4.5+ (step 20); scene a foliage through the editor perf project (setup fault,
  see above); Vulkan cluster debug view for skinned meshes (static only there).
- **Decisions taken:** default on, since no backend regressed; geometry detail Low 4 / Medium 2 / High, Ultra 1 px;
  `gpuDriven` not in a preset (a backend switch, not a quality level); list growth doubles up to 8M entries per view.
- **Traps:** the perf project copy predates the cluster build: run `asset_compiler --clusters <Content>` first;
  GL editor perf runs need `--env HE_HIDDEN_WINDOW=1` while the display sleeps; `he_perf_capture` with a 60-frame
  warmup on scene d measures a half-loaded scene (the GPU-driven numbers of that run were void).
- **Next steps:** 1. Step 20 on the PC (D3D12/D3D11/GL 4.5, Vulkan on the RTX 4070). 2. Rebuild scene a on a tile
  landscape template (`gen_reference_world.py --template` with a converted scene) and measure foliage again.
