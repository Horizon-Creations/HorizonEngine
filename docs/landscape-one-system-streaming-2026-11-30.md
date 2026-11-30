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
- **Open, in the order the numbers give:**
  1. Painting is the flight's largest item (2.9 ms a frame) and the frames that paint are GPU-bound: a page is three
     `RenderSceneImage` of the whole frame pipeline (colour, normal, surface). One pass with three targets, or a page pass
     that is not the frame pipeline. A page waits 183 frames at the 95th percentile.
  2. Memory: tiles are held twice (CPU + atlas, 744 MB). A tile beyond the range of its fine levels needs only its coarse
     mips (level 0 is three quarters of it; 87 % of the loaded disc lies beyond 3.5 km): load by level, re-load nearer.
  3. Why 64 m cells change the picture (then the cap can go: 4.75 instead of 5.30 ms on view 4).
  4. No render thread: the main thread encodes every pass. The workers do not wait for the GPU.
- **Traps:** a flat node larger than a tier rectangle silently falls to the in-place material; `HE_RVT_TIER_LOG=1` shows it.
  `git apply -R` of a file and back can leave its object stale: `touch` the files.
