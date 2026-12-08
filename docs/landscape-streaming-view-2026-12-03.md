# Landscape streaming view (Thema 348), 2026-12-03

The tile landscape (Thema 326) already had a block in the profiler's Streaming tab: tile
counts, memory against the budget, load statistics, the GPU atlas, and a 25 x 25 map around
the editor camera. Three pieces of this topic's goal were missing. This step adds them:

1. **Scene window overlay.** Show > Landscape Tiles is off by default, like Stats. Each tile
   is drawn as one square, lying on its corner heights and lifted 2 m. The colour shows what
   the store does with the tile: green resident, yellow loading, blue kept but not in memory,
   red just dropped, grey beyond the keep radius. The load and keep radius are drawn as two
   paler rings. The overlay reaches at most 24 tiles out.
2. **Dropped tiles.** The store forgets a tile the moment it drops it. So the editor keeps
   the resident set of the last store update it saw and compares it with the next one. A
   tile that left shows red for 2 s, both on the map and in the overlay. A tile that is
   loading again right away (an edit invalidated it) does not count as dropped.
   `LandscapeStore` is unchanged, so the IF-1 residency API stays untouched.
3. **HLOD line in the tab.** It shows how many entity cells have a baked proxy and their size
   in MB (`LandscapeRuntime::hlod()`). The proxies themselves draw only in the game
   (`GameApplication` owns `LandscapeHlodProxies`), so the editor has nothing live to count.

## Handoff

**Files**
- `src/HE_Editor/StreamingDebugView.cpp`: `TileWatch` / `watchTiles` / `tileStateOf` and
  `appendLandscapeTileLines` sit after `appendCellLines`. In `drawLandscape`: the HLOD line,
  the checkbox, and the map coloured by `tileStateOf`.
- `src/HE_Editor/StreamingDebugView.h`: declares `appendLandscapeTileLines`.
- `src/HE_Editor/ViewportPanel.h` / `.cpp`: `ShowFlags::landscapeTiles`, config key
  `ViewportShowLandscapeTiles`. The Mac menu, the toolbar and the config loop pick it up
  from `showFlagFields`.
- `src/HE_Editor/EditorApplication.cpp`: the overlay call next to the cells' one, outside
  play mode only.
- `src/HE_Editor/EditorHelp.cpp`: `Viewport Show/Landscape Tiles` and
  `Profiler/Show the tiles in the Scene window`. "Show All Overlays" now names the two
  overlays that are off by default.
- `tests/test_streaming_view.cpp`: the test "the tile landscape's tiles in the Scene window,
  with the ones just dropped". It uses a procedural world of 32 x 32 tiles. With the camera
  at one corner the squares are green and lie on the ground; after moving to the far corner
  the first corner's tiles are red.

**Verified**
- `test_streaming_view` green; red/green checked by hand: with the drop detection switched off the
  "dropped" check fails (0 red lines), with it on it passes. The test case takes ~12 s (most of it is
  the procedural world's coarse level).
- Full `ctest -j4` in a Release worktree build on the Mac: 419/419 green. `editor_help_audit.py --check` green.
- UI shot of the Streaming tab with the landscape (`HE_UI_DUMP_DIR`, file `streaming_tab_landscape.bmp`):
  HLOD line, switch, red dropped tiles on the map.

**Not verified**
- The overlay lines in the running editor on a real 100 km world: the headless dump does not go through
  the Scene viewport's debug-line block, so only the line data is tested (colours, heights, counts), not
  how it looks over real terrain.

**Next steps**
1. Look at it in the editor on the 100 km test world (Show > Landscape Tiles plus the
   profiler's Streaming tab) while flying.
2. If the 24-tile cap clips the keep radius on small tiles, scale the cap with the tile size.
