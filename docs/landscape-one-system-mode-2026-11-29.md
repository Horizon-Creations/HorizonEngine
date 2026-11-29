# One Landscape mode: every tool on tiles (topic 355, step 8, 2026-11-29)

Two tool sets existed: the Landscape mode (`src/HE_Editor/TerrainTools.cpp`, ~3000 lines, on a `TerrainComponent` entity) and a
smaller tile brush in the Details section (`LandscapeWorldTools.cpp`, on `HE::LandscapeEditSession`). This step moves the mode onto
the tiles. Part 1 is done; the table says what is left.

## Where each tool stands on tiles

| Tool (old mode, TerrainTools.cpp) | On tiles | Missing |
|---|---|---|
| Sculpt Raise / Lower / Smooth / Flatten / Roughen / Ramp (inline loops, 1176-1370) | yes, through `TerrainSculpt::apply` / `ramp` | rates may differ from the old inline code (not compared) |
| Mountain (drag area, Rect / Circle, preview, 1128-1175, 2667-2750) | one click in the brush's circle | drag area, shape, outline preview, Falloff / Seed / New Seed rows |
| Paint layer (993-1045, 1966-2085) | yes, layers by the material's names | texture group picker and group mix (`paintInGroup`, `enableGroupMix`), Fill With Layer, gap filling between frames, the per-layer share bars |
| Foliage paint (1055-1075, 2086-2207) | ONE density mask for all layers (erase; Ctrl grows) | per-layer masks, target density, layer list, Add Layer, Apply Foliage, Reset Mask |
| Water brush (1086-1118, 2208-2300) | paint / Ctrl erase / dig | level from ground or a number, offset, bed slope and roughness, close bed, an Erase toggle, grid resolution, tessellation |
| Lakes and bodies (2317-2630) | none in the UI (`LandscapeEditSource::water()` holds the table) | bodies list, To Lake / Detach / Select Spline (`WaterLake` takes a terrain Entity), per-body Physics / Fog / Waves / Caustics, Clear All Water |
| Heightmap import that replaces the ground (2892-3003) | only the Stamp entity | Apply / Import file onto existing tiles |
| Setup: material, texture group, Apply Group Meshes / Foliage, resets, resolutions (1713-1916) | the Details section has pack, streaming, far image | everything else |
| Create form + grid preview + framing (1403-1612, EditorApplication.cpp:4946) | Generate / Import / Migrate in the Details section | the form still creates a `TerrainComponent`; flip it last, with step 10 (tests that click Create, the tutorial, a project path for the pack, grid and framing at (0, 0)) |
| Undo | yes: one editor step a stroke | water-table and setup edits are not strokes: they need their own step |

Per-layer foliage masks and the group mix have NO place in the tile format (`LandscapeTile`: 12 weight channels, one foliage
density raster). What step 9's migration does with a terrain that has them is not checked: a blocker for step 11 until it is.

## Handoff

- **Topic / step:** 355, step 8 (id 1874). **Open**: part 1 of it is done.
- **Branch / commit:** `claude/landscape-one-system` @ `023e49796` + the commit with this doc (pushed).
- **Done (part 1):** in a scene with a tile world and no single landscape the Landscape mode shows its five tabs (Sculpt, Paint,
  Foliage, Water, Setup) and the tab arms the tile brush; the "Edit Tiles" switch, the Details section's brush block and its
  Undo / Redo Stroke buttons are gone. A stroke is one step of the editor's undo (Ctrl+Z, the history window), in order with
  scene edits. `[` / `]` resize the brush. Paint shows the material's layer names.
- **Files touched:** `src/HE_Editor/EditorUndo.h` (`setExternalState`; every entry carries `external`), `EditorUndo.cpp`;
  `src/HE_Scene/include/HorizonScene/LandscapeEdit.h` (`position()` / `moveTo()`, 64 steps);
  `src/HE_Editor/LandscapeWorldTools.cpp` (`drawModeTab`, `hasTileWorld`, `editPosition` / `moveEditTo` with the session's epoch in
  the upper 32 bits, the gate in `brushInViewport`); `TerrainTools.cpp` `renderPanel` (the tab strip for a tile world);
  `EditorApplication.cpp` (~2239, the hookup); `EditorHelp.cpp`.
- **Verified:** ctest 411/411; help audit. `test_landscape_world_ui`: "a brush stroke is one step of the editor's undo history, in
  order with scene edits" (session + EditorUndo: undo / redo / multi-step jumps) and "the mode's panel shows its five tabs…"
  (panel drawn headless, `HE_UI_DUMP_DIR` pictures looked at; a Raise stroke through `brushInViewport` with mouse input, Ctrl+Z
  and redo through `EditorUndo` with the landscape entity inside the restored world; a scene that still has a Terrain keeps the
  click for the old brush; a place of a session that is gone is ignored).
- **Not verified:** the mode in the running editor (only headless panel + brush); Paint / Foliage / Water / Mountain / Stamp
  strokes through the viewport (only Raise); collaboration (`CollabUndo`) with the new entry field; a scene reload in the
  middle of a history.
- **Decisions taken:** the undo keeps a POSITION in the session's strokes with every snapshot, not the tiles (megabytes a stroke);
  a scene with both kinds of landscape belongs to the single landscape's tools until step 11.
- **Traps:** `LandscapeWorldTools::setRuntime` must run before the pack opens (an editable runtime makes the edit overlay at
  `begin`), else `sessionNow()` is null and the panel says "no pack open". `ink()` of the test file counts the window background.
- **Next steps:** 1. Water on tiles: bodies list, per-body settings, To Lake, Clear, Erase toggle (edits of the water table need
  an undo step of their own). 2. Mountain drag area; heightmap import onto tiles. 3. Check the migration against per-layer
  foliage masks and group mix, report to the owner before inventing a format. 4. Flip Create, with step 10.
