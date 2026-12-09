# RVT page-table upload on OpenGL and Vulkan (topic 355, step 16, NN-WS03, 4.12.)

The far image from the material on GL / Vulkan was done on 29.11. (`cea4c2691`). Left was the table upload: a 100 km
volume's table is 2048² entries plus mips (22 MB), and GL and Vulkan took all of it again on every change. Both now have
`IRenderer::UpdateRvtPageTable`, which only Metal had: the shared side hands over the subtrees that changed.

## Numbers

Release, RTX 4070, 100 km tile world (`make_world.py … 100000`, converted on open), RVT on (1.6 cm, 8 pages a frame,
1024 slots), flight at ~283 m/s, `he_perf_capture.py`, 450 frames, before/after interleaved. "Before" is `fa33d2ecf`
plus profiler scopes. Medians over the reps (OpenGL 6, Vulkan 3):

| | OpenGL before | after | Vulkan before | after |
|---|---|---|---|---|
| table work, ms a frame (mean) | 3.8 | 0.05 | 33.5 | < 0.3 |
| frame work p50 / p95, ms | 14.5 / 18.3 | 9.4 / 14.1 | 62.4 / 80.9 | 27.9 / 34.9 |
| frames over the 30 fps budget (of 601) | 3-4 | 3-8 | 600 | 33-196 |

Table work = `Rvt::tileTables`, plus on Vulkan the re-upload in `UpdateRvtCold` (before `Vulkan::RvtTableRefresh`,
~17 ms; after `Vulkan::RvtTableUpload`). OpenGL's p99 swung in the first three pairs (after: 80 / 25 / 41 ms) with the
slow frames in `Rvt::paint`; the three later pairs were quiet (after 21-27, before 26-30 ms).

## Handoff

- **Topic / step:** 355 "One landscape system", step 16 (Hive 1882)
- **Branch:** `claude/landscape-one-system`
- **Done:** a page arriving costs the changed rectangles, not the 22 MB table, on OpenGL and Vulkan (numbers above).
- **Files:** `HorizonRendering/RvtTableMirror.h` (new: subtree rectangles, the CPU copy with what the texture lacks,
  which entry is each slot's own); `OpenGLRenderer.cpp` `UpdateRvtPageTable` (writes straight from the borrowed table);
  `VulkanRenderer.cpp` `rvtFlushTable` / `SetRvtPageTable` / `UpdateRvtPageTable` (rewrite slot -> hot/cold for the
  lacking rectangles only, into the upload batch, no wait; a slot turning hot or cold notes its own subtree, where it
  used to bump a version that re-uploaded every table); `tests/test_rvt_core.cpp`.
- **Verified (Windows, MSVC Release):**
  - temporary GPU read-back of the whole table after each upload, removed before the commit: OpenGL 650 partial updates
    (852 roots), Vulkan 1300 uploads (1284 partial), no wrong entry
  - Vulkan with validation and sync validation: the same two hazard messages before and after (a render pass, and a
    copy after a clear, both at frames 5-10), none new
  - `landscape_gpu_check --only gl` / `vulkan` exit 0 on the final code (the tool makes no RVT table: it only says
    nothing else broke)
  - manual far bake on the 40 km witness world (79 x 79 tiles): "100 region(s) painted from the material", OpenGL 91.4 s,
    Vulkan 96.8 s; the two `.far` images differ by at most 1 level and show mountain, snow and the F, not mirrored
  - ctest 419 of 419 on the final code (`sdk_example_project` has to run inside vcvars, it configures a project)
- **Changed after the captures:** a slot whose table was released notes nothing (it re-sent every other table as a whole);
  that branch does not run in a flight. Covered by `test_rvt_core` only.
- **Not verified:** MoltenVK; the AMD iGPU; a reshape of the table while frames are in flight (only the first set ran).
- **Decisions taken:** partial updates rather than a cheaper whole upload (D3D, step 18: the cost stays); Vulkan uploads
  at Set / Update time, as before, not later in `UpdateRvtCold`; Metal not touched (cannot be compiled here).
- **Suggested, not taken:** D3D11 / D3D12 still upload the whole table (5.2 / 6.7 ms a frame in step 18's run): the same
  `RvtTableMirror` would do for them. Metal keeps its own older copy of these rules and could use the header.
- **Pending:** Vulkan page painting in flight is about 15 ms a frame (`Rvt::paint`; OpenGL 4-5) and is now the largest RVT
  cost there. Opening an old scene logs `[ERROR] This scene holds a landscape of the old single kind` (`SceneSystems.cpp`)
  right before the editor converts it.
- **Traps:** PowerShell `>` keeps stdout only, so capture `landscape_gpu_check` through `cmd /c "… 2>&1"` to compare
  runs. `far_to_png.py` calls a `zstd` binary NN-WS03 does not have (`compression.zstd` does it). A flight with the
  read-back on every upload ran for more than 15 minutes.
- **Seen on the way, for step 11 (not its hardware check):** its commits up to `3b4dc69b5` compile with MSVC and ctest
  passes on Windows; convert-on-open ran on the 100 km (196 x 196 tiles, 7.0 s) and 40 km (79 x 79, 1.2 s) witness scenes.
- **Next steps:** 1. the D3D11 / D3D12 table upload through `RvtTableMirror`. 2. Vulkan page painting in flight.
