# Tile world: fine resolution and small tiles (topic 355, step 7, 2026-11-29)

Owner's decisions: no 1025 cap for big worlds (vertex spacing as a world setting, 2 / 1 / 0.5 m, budgets shown where the pack is
made) and smaller tiles for small worlds (512 m stays the default).

The pack format already carried `tileM`, `hCells` and `wTexels`. What did not follow was everything around it:

| What | Before | Now |
|---|---|---|
| 0.5 m tiles | refused: "9 height mips: the shader holds 8" | start: the coarse world stays at 32 m, six tile levels below it |
| Coarse world of a fine world | mip 4 of the tile: 16 m at 1 m, 8 m at 0.5 m (16 x the always-resident data) | 32 m for every spacing (`landscapeFirstCoarseLevel`) |
| Brush region | 1025 samples: 2 tiles of 1 m, 1 tile of 0.5 m (a 300 m brush failed) | 4097 samples: 4 tiles of every spacing, 16 of a 128 m tile |
| GI height field, water region | 4 tiles of 2 m, 2 of 1 m, 1 of 0.5 m | 2 km for every geometry, read at the mip that fits 1025 |
| A world of 128 m tiles | refused: "atlasWindow 64 is below the 160 tiles the loaded disc spans" | the disc is clamped to the world, the slot table grows to 256 |
| Converting a small terrain | always 512 m tiles at 2 m: a 500 m terrain of 1025 samples lost 3 of 4 | tiles and spacing from the terrain (`landscapeGeometryForTerrain`) |
| Editor | "512 m tiles" fixed | Tile Size and Vertex Spacing with the cost of a tile and of the load radius |

The paint, water and foliage rasters stay at 4 m whatever the vertices are (`landscapeGeometryFor`), so nothing that reads them changed.

## Handoff

- **Topic / step:** 355, step 7 (id 1873).
- **Branch / commit:** `claude/landscape-one-system` (pushed with this doc).
- **Done:** a tile world can be made with 128 / 256 / 512 m tiles and 2 / 1 / 0.5 m between vertices; it starts, draws, is brushed, lit
  by GI and gets water like the default one; the dialog shows what it costs.
- **Files touched:** `src/HE_Scene/include/HorizonScene/LandscapeSource.h:75` (`landscapeFirstCoarseLevel`),
  `LandscapeTileTerrain.h:75` (`kLandscapeRegionMaxResolution`, `landscapeRegionLevel`, `heightLevel` of `landscapeRegionTerrain`),
  `src/HE_Scene/src/LandscapeRuntime.cpp:147,160` (the mip rule, the growing slot table), `LandscapeGi.cpp:88`, `LandscapeWater.cpp:93`,
  `LandscapeEdit.cpp:571` (region of up to 16 tiles), `TerrainSculpt.cpp:176` (a field at its own resolution is not clamped),
  `LandscapePackBuild.cpp:194` (the geometry helpers, the conversion's choice), `src/HE_Editor/LandscapeWorldTools.cpp:502` (the
  two combos and the budget lines; help entries in `EditorHelp.cpp`), `src/HE_Tools/src/LandscapeGpuCheck/main.cpp` (`--hcells`).
- **Verified:** ctest 411/411 (new: `test_landscape_pack_build` "tile size and vertex spacing are a choice…", `test_landscape_gi`
  "tiles of 1 m…", changed: runtime, edit, gi). `landscape_gpu_check --only metal|gl|vulkan` exit 0 at the default and with
  `--hcells 512` (1 m; before: 6-8 failed checks and the edit scene). Help audit passes. In the editor on Metal: a 500 m terrain of
  1025 samples converted by `HE_CONVERT_LANDSCAPE=1` became 4 x 4 tiles of 128 m at 0.5 m, drawn with material and RVT
  (`landscape-one-system-geometry-2026-11-29/small-world-128m-05m-metal.jpg`).
- **Not verified:** D3D11 / D3D12 (no backend file changed; the scene side feeds the same `uHeightRect[8]`, clamped at
  `LandscapeRuntime.cpp:537`); `--hcells 1024` in the GPU check (the check's 32 x 32 procedural world of 1025² tiles takes
  longer than ten minutes to generate; 0.5 m is covered by the runtime test and the small world above); the two combos by a UI
  test or a click; brushing and water on a fine world in the editor; a 100 km world at 1 m (disk and time); frame times.
- **Decisions taken:** weights stay at 4 m; 0.25 m is not offered (the level rule would hold it, the memory would not); a larger
  `tilesPerSide` of GI or water now covers more ground at a coarser mip instead of being cut to four tiles.
- **Traps:** a pack keeps its geometry and its coarse level (both in the file): old packs load as before, a finer raster means
  making the pack again. Regions of 8 or 16 tiles are 2049 / 4097 samples a side (16 / 67 MB of heights while a stroke is open).
- **Next steps:** 1. Step 8 (every tool on tiles): brush and water on a 1 m and a 128 m world are its first checks.
  2. NN-WS03: `landscape_gpu_check --only d3d11|d3d12 --hcells 512`.
