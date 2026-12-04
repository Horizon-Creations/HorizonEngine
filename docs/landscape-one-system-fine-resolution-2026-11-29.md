# Tile world: a 100 km world at 1 m, and what a km2 costs (topic 355, step 7, 2026-11-29)

Owner's decision: no 1025 cap for big worlds (vertex spacing per tile as a world setting, 2 / 1 / 0.5 m, budgets shown in the create
dialog) and smaller tiles for small worlds (512 m stays the default). What was built is in
[`landscape-one-system-geometry-2026-11-29.md`](landscape-one-system-geometry-2026-11-29.md) (committed in a949baf94 by a parallel
session). This doc is the proof the step asks for: the 100 km world made, streamed and sculpted at 1 m, and the RAM and disk a km2 costs.

## What was run

`he_tests -tc="fine worlds: the 100 km*"` with `HE_FINE_WORLD_DIR=<folder>` (`HE_FINE_WORLD_SPACING` metres, `HE_FINE_WORLD_TILES` a side,
`HE_FINE_WORLD_TILE` metres; `tests/test_landscape_edit.cpp`, `fineWorld()`). It is off without the folder: it takes minutes and gigabytes.

1. **Create:** `buildProceduralPack` with `landscapeGeometryFor(512, spacing)`: the function behind the dialog's *Generate Procedural World*
   (`LandscapeWorldTools::startGenerate`), the default 12 octaves and the codec the editor uses (`LandscapeCodec::best()`), all hardware
   threads but one at `nice 10`.
2. **Stream:** `LandscapeRuntime::beginFromPack` (editable), the camera in the middle tile, default config (8 km radius, 350 MB budget),
   updated until the store is settled.
3. **Sculpt:** `LandscapeEditSession` + the single landscape's own `TerrainSculpt::apply` (Raise 12 m): once in the middle of a tile (one
   tile written), once on the border to its west (two tiles written, the shared samples agree); the ground at the dab is +12 m afterwards.

Disk = the finished pack file. RAM = `LandscapeStore::stats().residentBytes` (decoded tiles, every mip, what the byte budget counts) and the
process's peak from `/usr/bin/time -l` (`maximum resident set size`). Machine: the Mac of this device, Release, other jobs running (so the
seconds are an upper bound). Not measured: the GPU atlas (the dialog says it holds about the same again; no window was opened here).

## Result: the 100 km world

196 x 196 tiles of 512 m = 100.35 km a side = 10 071 km2 (the Catania baseline's size).

| | 2 m | **1 m** | 0.5 m |
|---|---|---|---|
| Vertices a tile | 257 x 257 | **513 x 513** | 1025 x 1025 |
| Made | 548 s (9 min), 14.3 s per 1000 tiles | **1392 s (23 min), 36.2 s per 1000 tiles** | not made (see below) |
| Disk, whole world | 3.59 GB = 0.37 MB per km2 | **5.80 GB = 0.59 MB per km2** | |
| Streamed (8 km radius, 350 MB budget) | 836 tiles in 3.6 s, 349.9 MB | **380 tiles in 1.6 s, 349.8 MB** | |
| Always resident: the coarse world (32 m grid) | 32.1 MB | **32.1 MB** | |
| Process peak (build + stream + sculpt in one run) | 546 MB resident, 523 MB footprint | **469 MB resident, 515 MB footprint** | |
| Sculpt | | **region 513 samples (one tile), 1025 across a border; both strokes landed** | |

The coarse world is 3137 x 3137 samples at every spacing: the first coarse level moves up one mip for every halving of the spacing
(`landscapeFirstCoarseLevel`), so it does not grow with the vertices.

## Result: per km2

The 100 km world is smooth (the generator's lowest frequency is 6 cycles over the world, so a tile of a world this size is nearly flat and
compresses well). The same generator on a 16 x 16 tile world (8.2 km a side, 67 km2) has the same 6 cycles over 8 km, i.e. far more
relief per tile, and is the harder case. Both are real packs written by the same call. Procedural noise is not a survey: real height data has
noise in its low bits (`roughLsb` of the generator), so **the decoded size below is the ceiling for disk** (a pack never holds much more than
its decoded tiles).

| Per km2 | 2 m | 1 m | 0.5 m |
|---|---|---|---|
| **RAM**, decoded tile, all mips (measured: store bytes / tiles / 0.262 km2) | 1.60 MB | **3.51 MB** | 11.2 MB |
| The same by the dialog's `landscapeGeometryBudget` | 1.79 MB | 3.70 MB | 11.3 MB |
| **Disk**, 16 x 16 tiles (67 km2, rough) | 0.80 MB | 1.49 MB | 3.70 MB |
| **Disk**, 100 km world, 196 x 196 tiles (smooth) | 0.37 MB | **0.59 MB** | (3.70 x 0.59 / 1.49 = about 1.5 MB, not made) |
| Make it, per 1000 tiles (all threads but one) | 14.9 s | 35.7 s | 125 s |

What that means for a 100 km world (10 071 km2):

- **Everything resident** would be 16 GB at 2 m, 35 GB at 1 m, 112 GB at 0.5 m (plus about as much again on the GPU): streaming is not an
  option for it, which is why the "no streaming" mode stops at `kLandscapeKeepAllMaxTiles` (1024 tiles).
- **The default 350 MB budget** holds 219 km2 at 2 m (the 8 km radius is 201 km2), 100 km2 at 1 m (a radius of 5.6 km) and 31 km2 at
  0.5 m (3.2 km). The store shrinks the radius to the budget, the far ground comes from the coarse world; at 1 m a 700 MB budget holds
  the 8 km radius, at 0.5 m 2.2 GB do. The dialog shows this line in warning colour when the radius does not fit the budget (picture
  attached to the topic).
- **Disk** at 1 m: 5.8 GB measured for the smooth world, 15 GB at the roughness of the 8 km world, 35 GB if nothing compresses. At 0.5 m
  and a rough world the 100 km world is about 36 GB. Disk is read tile by tile (12 bytes of index in RAM per tile: 460 KB for 38 416 tiles).

## What capped a big or small world, reader by reader

The 1025 samples are the limit of a `TerrainComponent` that becomes meshes or a body. Only the readers that build one still need it; the
others never did.

| Reader | Needs 1025? | Now |
|---|---|---|
| Brush region (`LandscapeEditSession::focus`) | no: a field on the stack | `kLandscapeRegionMaxResolution` = 4097 (4 tiles of 0.5 m or 1 m, 16 of 128 m). `TerrainSculpt::ensureHeights` keeps a field at its own size (it used to resample 2049 to 1025 under the brush) |
| Water region, GI height field | yes: a `TerrainComponent`-shaped field | the tiles are read at the mip that fits (`landscapeRegionLevel`): the region keeps its 2 km at a coarser vertex spacing; the water's own raster is 4 m and did not follow the vertices anyway |
| Foliage per tile (`landscapeTileTerrain`) | one tile at a time: 1025 is 0.5 m exactly | unchanged; 0.25 m is not offered |
| Physics, navigation | no | read a tile at `heightDim(level)` / `hCells` (code read, not run on a fine tile) |
| Quadtree, atlas, store | no | the 0.5 m case starts (`test_landscape_runtime`); a 128 m world needed the slot table to grow (`LandscapeRuntime.cpp`, the other doc) |

Small worlds: the dialog offers 128 / 256 / 512 m tiles (a 300 m island is nine 128 m tiles) and *Migrate Terrain to Tiles* takes the
tiles and the spacing from the terrain (`landscapeGeometryForTerrain`, as the scene migration does): a 300 m terrain is 3 x 3 tiles of
128 m (`test_landscape_world_ui`), not one 512 m tile that is mostly empty.

## Handoff

- **Topic / step:** 355, step 7 (fine resolution and small tiles): the proof and the numbers. The code is a949baf94.
- **Branch / commit:** `claude/landscape-one-system`, pushed (see the log of this branch for the commit with this doc).
- **Done:** a 100 km world at 1 m was made with the dialog's create function, streamed from its pack and sculpted (two strokes, one and two
  tiles); RAM and disk per km2 are above, measured. *Migrate Terrain to Tiles* in the dialog takes tiles and spacing from the terrain.
- **Files touched (this run):** `src/HE_Editor/LandscapeWorldTools.cpp:154` (`startMigrate` has no geometry argument), `.h`,
  `EditorHelp.cpp` (its entry), `tests/test_landscape_edit.cpp` (`fineWorld`, "fine worlds" x 2), `tests/test_landscape_pack_build.cpp`
  (per km2), `tests/test_landscape_world_ui.cpp` (generate with a geometry; migrate 1024 m and 300 m).
- **Verified:** the 100 km run above (log attached); `he_tests` "fine worlds" (1 m 3x3, 0.5 m 2x2, 128 m at 0.5 m 4x4, 256 m at 1 m 4x4:
  region = tile or two tiles at every vertex, both strokes land, the store holds the decoded tile the dialog prices, which adds 3 bytes
  per paint texel for the water and foliage rasters a generated tile does not have);
  `ctest -R test_landscape` and `editor_help_audit.py --check` (1301/1301); `HorizonEditor` builds; the dialog drawn headless.
- **Not verified:** D3D11 / D3D12 / Windows; the GPU atlas bytes; frame time or a flight over a 1 m world; the dialog by a click (it is
  drawn, not driven); the water brush and foliage on a fine world; the 100 km world at 0.5 m (80 minutes and about 40 GB to make; its
  numbers above are scaled from the 8 km world); real survey data (the disk numbers are the generator's); a pack that is not procedural.
- **Decisions taken:** the 100 km run is a gated test, not a CI test (minutes and gigabytes); the same code path as the quick table test.
  *Migrate* does not follow the dialog's Tile Size / Vertex Spacing (the terrain has its own).
- **Decisions suggested, not taken:** a default byte budget that scales with the spacing (the 350 MB default is the 2 m world's; at
  1 m it holds 5.6 km of radius, at 0.5 m 3.2 km); a "Make 100 km world" button that warns when the estimate (disk) is over the free space.
- **Traps:** a parallel session (the owner's, "Claude Fable 5.2") worked in this worktree and committed my edits to shared files with its
  own (`git add` of everything): read `git log` before assuming what is uncommitted. The 100 km run needs the pack folder to hold 6 to 15
  GB and writes `fine_world.hlp.part` first. Do not relink `he_tests` while it runs.
- **Next steps:** 1. Step 8 (every tool on tiles): brush and water on a 1 m world are its first checks. 2. Scale the default byte budget with
  the spacing (`LandscapeWorldComponent::budgetMB`, shown by the dialog). 3. NN-WS03: `landscape_gpu_check --only d3d11|d3d12 --hcells 512`.
