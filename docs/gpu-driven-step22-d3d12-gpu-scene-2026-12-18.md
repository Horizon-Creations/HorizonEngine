# GPU-driven step 22: D3D12 uploads the GPU scene and keeps the meshes in one pool

Hive topic 384, step 22 (id 2241), NN-WS03 (Windows, RTX 4070 + AMD iGPU). The draw path on D3D12 stays CPU in this step;
steps 4 (GpuSceneMirror) and 5 (geometry pool) were Mac/Vulkan so far, this gives D3D12 the same data.

## 1. What changed (`src/HE_Rendering/src/Backends/D3D12/D3D12Renderer.cpp`)

- **Geometry pool.** Static meshes no longer own a vertex and an index buffer: `GpuMesh::geo` is a range in `m_geoV`/`m_geoI`
  (`HE::GeometryPool`, 16 MB + 8 MB to start, doubling; `HE_GEO_POOL_KB=<n>` starts smaller). DEFAULT-heap buffers filled by
  `CopyBufferRegion` from a persistently mapped upload arena per frame slot (`m_stage`, 4 MB chunks, an oversized copy gets its own
  upload buffer). A grown pool gets bigger buffers, the old bytes are copied on the GPU, the views of every pooled mesh are repointed
  (`repointMeshViews`), the old buffer retires through `m_retiredTextures`. The cube (`uploadMesh`) and the motion trails stay as they were.
- **GPU scene tables.** `uploadGpuScene` (once per walk, scope `D3D12::GpuScene`) runs `GpuSceneMirror::update`, resolves the mesh table
  from the mesh cache, and copies only `dirtyRanges()` per table (Instances/Params/Sections/Extras/Meshes; the Materials table is step 6's
  and is skipped). A table that outgrew its buffer is replaced (need x 1.5, at least 64 KB) and filled whole. Bytes go into
  `meshStreamCounters().instanceUploadBytes`, so an unchanged frame reads 0.
- **Explicit states.** Buffers are created in COMMON; every buffer tracks `cur`/`rest` and every fill is `rest -> COPY_DEST -> rest`
  through `toState`. The copies are recorded on the frame's command list (`resolveMesh(cl, ...)`); the editor previews and RVT pages
  execute immediately and `Render()` submits the frame list last, so no list that draws a mesh runs before the list that copied it.
- **Shared with Vulkan.** `HE::contentMeshMaterial` (`GpuScene.h:241`, `GpuScene.cpp:220`) is the mesh -> material lookup both backends
  use now (Vulkan had it inline, `VulkanRenderer.cpp:12388`). Metal still has its own copy (`MetalRenderer.mm:8960`).
- **A bug on the way:** the RVT page override rewrote kept objects' materials behind the extractor's memo; Vulkan got `meshMemo.reset()`
  there in step 4, D3D12 did not (`D3D12Renderer.cpp:14511`).
- Test: `tests/test_gpu_scene.cpp:369` (the lookup: resident, named-but-not-resident, none named, unknown mesh, null manager).
- Docs tidy (queen's order): `docs/gpu-driven-pc-measurements-2026-12-11.md` no longer claims committed per-run logs.

## 2. Verified (D3D12, RTX 4070 unless noted; baseline `base22` = the same tree with step 21's `D3D12Renderer.cpp`)

Scenes b (3000 objects) and d (100000), the Test project (built-in sphere + cube = **two pooled meshes**), cam `0,25,90,0,-0.25`.
Raw: `docs/perf-audit/raw-gpu-driven-step22/` (`results22.csv`, `raw/*.summary.json`, scripts `run22.py`, `series22.py`, `pairs22.py`).

| Done-when | Result |
|---|---|
| Verify mode, 0 mismatches | `HE_EXTRACT_VERIFY=1` + debug layer, 300 frames after warm-up: 0 "differ from a fresh build", 0 "mesh table differs" on b and d, 0 debug-layer errors. Also on the AMD iGPU (b): 0 / 0, 8 WARN = base's 8. Vulkan b (validation on, `VulkanRenderer.cpp` changed): 0 mismatches, 3 [ERROR] lines = base's 3. |
| Unchanged frame uploads 0 B | All 12 steady windows (300 frames) of the new editor: 9 perf reps (b x3, d x6) + verify b and d on the RTX + verify b on the AMD: `instanceUploadBytes` 0. Steady `D3D12::GpuScene` scope p50: 0.0009 ms (b), 0.003 ms (d). |
| The counter and the path are not dead | Positive control from frame 0: b = 3 upload frames x 576,032 B (3000 x 192 B + 32 B mesh table) = 1,728,096 B; d = 3 x 19,200,032 B = 57,600,096 B, last upload frame 2418 of 2600. The three uploads are the three full extractor rebuilds the log names (walks 2416-2418); nothing after. |
| Debug layer clean, picture equal | Capture frame 450, debug layer on: px>2 = 0 and max diff 0 in every pair: base/base and new/new (controls), base/new (b, d, 2 reps each), forced pool grow (below). 0 debug-layer errors in all 26 D3D12 runs that had the layer on, WARN counts equal to base (b 9/9, d 10/10). The pictures are not blank (22,999 / 25,911 colours) and the diff tool sees b vs d (367,489 px). |
| Pool grow with data in it | `HE_GEO_POOL_KB=18` (holds either mesh's vertices, not both): log "geometry pool buffers now 36 / 18 KB", the first mesh's bytes copied over, picture identical to base (b and d, 2 reps). **`HE_GEO_POOL_KB=1` is NOT a witness here**: the sphere comes first, the pool grows once from "no buffer" and the cube fits. |
| Tests | `he_tests` 6958/6958 (full suite, scratch APPDATA); `test_gpu_scene` new case passes. |

Perf (no debug layer, hidden window, desktop on mains, power plan "Balanced", interleaved reps, paired deltas new - base):

| | GPU p50 ms (base -> new, per rep) | median delta | CPU p50 median delta | VRAM |
|---|---|---|---|---|
| b, 3 reps | 0.641/0.599/0.615 -> 0.609/0.610/0.608 | -0.007 (range -0.032..+0.011) | -0.041 ms | +24.9 MB |
| d, 6 reps (r4-r6 new first) | 4.91/4.49/3.97/5.21/5.17/4.87 -> 4.86/5.16/4.80/5.16/5.17/4.79 | -0.022 (range -0.083..+0.835) | +0.149 ms (range -1.33..+3.49, one 17.2 ms outlier) | +51.6 MB |

Within the noise on both scenes (base's own GPU p50 spread on d is 3.97-5.21 ms). The VRAM is the pool (24 MB up front) plus the
tables at 1.5 x their need (d: 19.2 MB -> 28.8 MB); nothing reads the tables yet, it is paid ahead for step 23+.

## Handoff

- **Topic / step:** 384, step 22 of 29 (id 2241)
- **Branch / commit:** claude/project-thread-m36wtj @ 4ccdf7324 (code) + the evidence commit after it (pushed: no)
- **Done:** D3D12 holds meshes in one pool and mirrors the instance/param/section/extras/mesh tables with dirty-range upload; verify clean on b/d, 0 B steady, picture bit-equal, debug layer clean.
- **Files touched:** `D3D12Renderer.cpp` 11816 (`GpuBuf12`), 11892 `replaceBuffer`, 11935 `uploadPooledMesh`, 11972 `uploadGpuScene`, 12058 `resolveMesh`, 6561 mesh invalidation, 14511 RVT memo reset, 14656 the call, 16988 pool tick, 17174 staging reset; `GpuScene.h:241`/`GpuScene.cpp:220`; `VulkanRenderer.cpp:12388`; `tests/test_gpu_scene.cpp:369`.
- **Measured binary:** `new22` = the first build of the step-22 sources (`HorizonRendering.dll` linked 14:30:35, commit 14:30:49); the current deploy is a later relink of the same sources: the PE `.text` of both is byte-identical (SHA-1 compared), only `.rdata` (debug directory) differs. `base22` = step 21's `D3D12Renderer.cpp`, its `.text` differs from both.
- **Verified:** section 2 (commands: `series22.py verify|pictures|grow|posd|perf|perfd`; `pairs22.py`; picture diffs with `raw-gpu-driven-step20/ppmdiff.py`).
- **Not verified:** **no check reads the D3D12 table buffers back**: verify mode compares the CPU mirror with a fresh rebuild (common code) and the picture does not depend on the tables yet, so a wrong destination offset in `stagedCopy` or a missed dirty range would pass every witness above; the positive controls only upload whole tables (a partial dirty upload, e.g. one moved object, was never witnessed). The first step that reads the tables on the GPU must add a readback compare against `m_gpuScene.data()`. Also: a negative control for the grow copy (dropping the copy and seeing the picture change was not run); D3D12 on a third vendor (explicit-state model checked by NVIDIA's and AMD's debug layers only); skeletal meshes (untouched, still own buffers); scene a/c (foliage, tiles) on D3D12; meshes beyond the sphere and cube (the PC has no real mesh project: the grow witness is the only multi-mesh path).
- **Decisions taken:** pool buffers start at 16 + 8 MB like Vulkan; tables replaced at 1.5 x need; Materials table skipped until step 6; copies recorded on the frame list (submission-order argument in section 1) instead of a separate copy queue; `contentMeshMaterial` shared instead of copying Vulkan's block a third time.
- **Decisions suggested, not taken:** make `HE_GEO_POOL_KB` smarter or add a second test mesh to the Test project so the default scenes exercise a grow; port `contentMeshMaterial` to Metal (not buildable here).
- **Pending:** Metal's own copy of the block (`MetalRenderer.mm:8960`); Materials table (step 6) and SRVs/bindless reads of the tables (step 7) on D3D12; D3D11 and GL 4.3+ still have neither the pool nor the tables; cube and motion trails outside the pool.
- **Traps:** `HE_GEO_POOL_KB=1` proves nothing on b/d (above). The impl is an aggregate initialised with `{}`: members with an explicit ctor need `= T{}`. A deploy built from a different tree than the one you A/B silently measures the wrong code: snapshot `base22`/`new22` and keep them. Scene d's `--warmup` counts frames, not seconds: a short window starts before the scene is loaded (summary shows total 0): `pos-d-new` in `results22.csv` is that invalid run, superseded by `pos-d-new-long`.
- **Next steps:** 1. The next D3D12 step that reads the tables on the GPU adds the readback compare above, and starts from `m_gpuSceneBufs` (SRV/UAV views, `k_sceneRest`) and `m_geoV`/`m_geoI` (`k_geoVRest`/`k_geoIRest`): decide the rest states the compute pass needs and change them in one place. 2. Re-run `series22.py grow` after any pool change. 3. Add a second real mesh to the PC test project.
