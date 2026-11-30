# Tile landscape: what the streaming costs, measured, and what was done about it (topic 355, 30.11.)

Metal, M5, the owner's Catania copy (a flat world: its tiles are 0..1 m) and a scratch world with relief. "Flight" is step
20's `docs/rvt-flight-perf-2026-11-27/fly_tiles.json` (300 m/s at 235 m, 361 frames), `scripts/he_flythrough.py --stats-only`.

## The meter (`LandscapeMeter.h`)

`LandscapeRuntime::meter()` / `RvtLandscape::meterReport()`, reset by a flight at its first recorded frame and printed at
its end (`Flythrough: landscape: ...`, `landscape memory`, `virtual texture`). Per frame on the main thread: the store's
update, the atlas, every quadtree selection together, the packing of uploads. Per tile: from its load being scheduled to its
upload. Per frame: the share of the ground that wanted a tile level and got the coarse world (`LandscapeSelectStats`). Per
page: frames from a pixel's first report to its painting; the painting's wall time.

First reading of the flight (before any change of this day):

| what | p50 | p95 | max |
|---|---|---|---|
| store update, ms | 0.01 | 0.33 | 0.53 |
| all selections of a frame (39 of them), ms | 0.07 | 0.15 | 0.18 |
| packing uploads, ms | 0.00 | 2.14 | 3.07 |
| a tile's wait, ms | 36 | 75 | 113 |
| ground starved of its tile, % | 0.00 | 3.12 | 4.17 |
| a page's wait, frames | 7 | 183 | 236 |
| painting, ms a frame | 2.46 | 8.44 | 14.3 |

So: sharing one patch list between the passes was NOT worth doing (0.07 ms for all 39 selections), and was dropped.

## What was changed

1. **Upload packing in the load job** (`LandscapeStoreConfig::packForGpu`, `LandscapeTile::packed`, taken by the frame that
   uploads): main thread 2.14 -> 0.00 ms at the 95th percentile.
2. **The page table in parts** (`RvtManager::takeTableRoots` / `pageTableRef`, `IRenderer::UpdateRvtPageTable`, Metal:
   `RvtTable::pending`, `NoteRvtSlotState`). A frame that paints pages copied the whole table (21 MB a tier) on the main
   thread and uploaded it: `Rvt::tileTables` 1.62 -> 0.07 ms, `Metal::RvtTableUpload` 2.15 -> 0.38 ms a frame (profile of the
   frames that paint eight pages each). Each ring texture is written with what it lacks since ITS last write; a slot going hot
   or cold names its page's subtree. `HE_RVT_TABLE_PARTIAL=0` is the A/B; `HE_RVT_TABLE_VERIFY=1` keeps a CPU copy of every
   ring texture and compares it with the whole remapped table after each upload: 1200 uploads of a flight, 1065 partial, 0
   wrong. Only the tile ground's two tiers and only Metal take parts; the others get the whole table as before.
3. **Flat ground above the tile levels** (`updateCoarseRelief`): the coarse world's finest grid is the tiles' own samples at a
   coarser stride (asserted in `test_landscape_runtime`), so one measure covers all levels; made on a worker when the coarse
   window changes. A flat node is split along the edges of the virtual texture tiers (`setTierRects`): unsplit, a flat world
   was ONE patch that lay in no tier and ran the whole material (5.2 ms). **Capped at 32 m cells** (`reliefMaxCellM`): with
   64 m cells the ground's fine pattern at eye height came out in rows (11 % of the ground's pixels off by more than 8/255
   against the same frame without; at 32 m bit-identical at four camera positions, 0.6 to 2 m up; 47 pixels on the horizon
   line differ, the world's edge 50 km out). Uncapped the views would be 2.48 / 4.75 / 2.69 ms.
4. **Staging buffers of the page table as large as the upload**: GPU memory of the flight 2348 -> 2254 MB.

## Result

G-buffer bucket with GI, p50 ms, old / tiles on 29.11. morning / now: view 1 2.05 / 5.56 / 2.63, view 4 4.40 / 9.64 / 5.30,
view 5 2.13 / 6.73 / 2.84. Flight, frame work p50 / p95: everything of 29. and 30.11. off by its switches 6.6 / 14.8 ms,
on 6.05 / 9.75 ms (two runs); sharpness 2.160 (2.159 before), no frame-to-frame jump.

Memory of the flight's end (`landscape memory`, the renderer's log): tiles decoded on the CPU 350 MB (836 tiles, the budget),
the atlas on the GPU 394 MB (the same tiles again), coarse world 32 MB, page pool 190 MB hot + 71 MB cold, page tables 2 x
(manager 22 + renderer copy 22 + ring 4 x 22) = 264 MB. Process 2.45 GB against 1.27 GB of the old landscape.

## Handoff

- **Commits** on `claude/landscape-one-system`: `8c4e9b6be` (meter), `9cbe011de` (packing), `a01435a04` (table in parts),
  `8e5b68965` (coarse levels), `09d523fbc` (staging, memory line). CI 46331236340 dispatched, not read.
- **Verified:** ctest landscape|rvt|terrain|material|shader 57/57 (new cases in `test_landscape_runtime`, `test_rvt_core`,
  `test_landscape_quadtree`); `landscape_gpu_check --only metal` exit 0; the numbers above; the verify run.
- **Not verified:** any backend but Metal. The scene-side parts run there too: packing in the load job, the coarse-level
  flat rule (D3D / Vulkan / GL draw skirts since `0a963692b`, so they get flat nodes of level 4 now) and the tier-edge split.
  A world with relief BESIDE flat ground at eye height. Edits while the coarse relief is being remade (no flat node above the
  tiles for those frames: within the tolerance by construction, not looked at).
- **The four open points, as they stand (30.11., second round; commits `7aca73b47`, `28d8748ce`, `7317e7670`, `c53b049e9`,
  merge of release/0.8.0 `e1338f7c6`):**
  1. **Painting: done in part.** A page is still three passes over the scene (colour, normal, surface), but each now ends
     after the scene pass: `rvtStore` (compute, `MetalRenderer.mm`, in `kRvtPackMSL`) writes the HDR target into the pool
     slice inside the frame's command buffer. No tonemap pass, no filter pass, no second command buffer, no page target.
     Flight, same morning, switch off / on: painting p50/p95 2.95/6.3 -> 2.2/3.9 ms, frame work 6.4-6.9/10.7-11.5 ->
     5.8-5.9/9.6-10.6 ms. **The old way's frame work was 5.9-6.05/9.6-9.75 the day before** (same painting, 2.9 ms): 0.6 ms
     came in outside painting with the release merge or the machine's state, cause not looked for (the deployed
     materials are the regenerated ones, `diff -rq` clean). So against the last report the frame is where it was;
     against today's build without the switch it is 0.6-0.8 ms shorter. `HE_RVT_PAGE_STORE=0` is the old way.
     Pages: `HE_DUMP_AUTOLAND=1 HE_DUMP_HLODBAKE=128 HE_DUMP_RVTTEST=1` (slice against readback through the tonemap
     path): 17 of 27 slices byte-identical, worst 1/255 (old way: 19 of 27, worst 1/255); position layers 0 wrong.
     NOT done: one pass with three targets (needs a material fragment variant with three outputs; nothing in the
     engine has one).
  2. **Tiles held twice: done.** `LandscapeStore::shedData` (called from `LandscapeRuntime::updateAt`): a resident tile
     the atlas holds, farther than `cpuDataRadiusM` (3 km, or the readers' reach if larger) x 1.25 from every anchor
     (camera, physics, navigation), drops its decoded data and keeps its place; `tile()` is null for it, `serial()` stays,
     so the atlas does not upload again; nearer than the radius it is loaded again (`derive=false`: no relief, no
     packing). Counter 350 -> 89 MB; heap in use 918 -> 634 MB; **process footprint only 50 MB lower**: macOS keeps the
     freed pages in its zones (`malloc_zone_pressure_relief` gave back 0). Frame time and pictures unchanged (flight,
     frames compared). `HE_LANDSCAPE_DATA_RADIUS=0` switches it off. Readers checked for null: GI, water, navigation,
     foliage, physics, atlas.
  3. **64 m cells: closed, the cap stays** (comment at the cap in `LandscapeRuntime.cpp`): 32 m cells are bit-identical
     from 1 to 137 km from the origin, 64 m shows from 28 km. Only a per-fragment position would lift it.
  4. **Render thread: not built.** Sample of the flight's main thread: waiting for the GPU is 0.6 % of its work, so a
     render thread wins back no wait; it could only overlap the encode with the rest of the frame (UI + scene systems,
     about 15 %) at a frame of latency. A page render on a worker is not possible as it is: `RenderSceneImage` swaps some
     twenty renderer members and encodes through the primary window's frame. Its own topic.
- **Page table upload, reworked (`b8f4ea531`, Metal):** it was 417 of the main thread's ~2900 working samples. Counted on
  the flight: every change was written four times (a ring of four textures written in turn) and every painted page was
  noted twice (the manager's root and its slot going hot): 493 M entries, 159 k rectangles and 68 whole-table uploads in
  361 frames. Now ONE texture updated in place (the upload's command buffer is committed on the one queue before the
  frame's, so it runs behind every frame in flight), `RvtTable::pending` holds roots without repeats, and one `changed`
  mark replaces `stateVer` + `dirty` (a table nothing was noted for is not uploaded). About 100 M entries and 12 whole
  uploads; frame work 5.85 -> 4.9 ms p50 (three flights in a row, painting unchanged at 2.35); device memory 100-200 MB
  lower. `HE_RVT_TABLE_VERIFY=1`: 960 uploads, 0 wrong entries, 15 readbacks of the texture, 0 differing.
  Still there: 70 % of the rewritten entries come from a coarse page's slot going hot or cold (its whole subtree reads
  differently, because the entry is rewritten slot -> slice on the CPU). The design that ends that is the slot's state in
  a small table of its own that the shader reads (`RvtLookup.h`, all backends): not done, needs Windows.
  Later flights that morning ran 3.7 to 7.5 ms with the machine in use: compare runs taken back to back only.
- **CI:** 46364726855 green (`b6f0cd287`). 46372139867 Linux red on `test_jobsystem` (a race in the test, fixed in
  `c53b049e9`); 46376494275 dispatched, not read.
- **Black blocks and stripes under the camera, far from the origin (`92eed7b20`, Metal):** the ground's vertex stage
  multiplied the origin-relative position with the view-projection in float; the picture survives that, the depth does not
  (it is the difference of z and w, 2 * near: millimetres of rounding per vertex are metres of depth). The deferred
  resolve read the ground's position below the ground, so it shadowed itself with the cascades and with GI; forward was
  clean. Now `MetalLandscape::encode` folds the camera into the matrix in double and the vertex functions multiply
  (position - camera); the material's vertex stage under `HE_LS_CLIP_CAMERA_RELATIVE`, set for Metal only. Catania 60 km
  out, look-down pan and along the ground, GI off and on: 12.9 % black in the worst frame -> 0.00 %. Metal's caster bias
  for the ground (`FarOriginPrecision.h`, point 2) covered this and is removed.
  **Open, needs Windows:** D3D11, D3D12, Vulkan and OpenGL still multiply the origin-relative position (and keep the
  caster bias): fold `cameraRel` into the matrix where each fills the landscape's globals, subtract it in their vertex
  functions, set the define for their material variant. Not looked at: the mesh passes at 50 km (their matrix is made per
  object on the CPU, so the same cancellation is one constant per object there).
- **Traps:** `he_flythrough.py --set` writes into the config of its `--cfgdir` and the value stays for every later run with
  that folder (a `RenderPath=0` made hours of "deferred" runs forward ones): a fresh config per run. Catania's day runs in
  120 s: switch the cycle off in a copy of the scene for anything about shadows.
  A flat node larger than a tier rectangle silently falls to the in-place material; `HE_RVT_TIER_LOG=1` shows it.
  `git apply -R` of a file and back can leave its object stale: `touch` the files. A changed `LandscapeRuntimeConfig`
  needs `landscape_gpu_check` rebuilt too (it failed with a config error from a stale binary). `scripts/he_shot.py --help`
  writes a picture into the tracked file `--help` at the repo root (checked in by `4f8bdb988`).
