# One Landscape mode: every tool on tiles (topic 355, step 8, 2026-11-29)

Two tool sets existed: the Landscape mode (`src/HE_Editor/TerrainTools.cpp`, ~3000 lines, on a `TerrainComponent` entity) and a
smaller tile brush in the Details section (`LandscapeWorldTools.cpp`, on `HE::LandscapeEditSession`). This step moves the mode onto
the tiles. Part 1 is done; the table says what is left.

## Where each tool stands on tiles

| Tool (old mode, TerrainTools.cpp) | On tiles | Missing |
|---|---|---|
| Sculpt Raise / Lower / Smooth / Flatten / Roughen / Ramp (inline loops, 1176-1370) | yes, through `TerrainSculpt::apply` / `ramp` | rates may differ from the old inline code (not compared) |
| Mountain (drag area, Rect / Circle, preview, 1128-1175, 2667-2750) | one click in the brush's circle | drag area, shape, outline preview, Falloff / Seed / New Seed rows |
| Paint layer (993-1045, 1966-2085) | yes, layers by the material's names; on a world with mixed groups the group is picked too (`paintInGroup`) | turning the mix ON for an existing tile world (every tile's shares have to be written: a pack job), turning it off, Fill With Layer, gap filling between frames, the share bars |
| Foliage paint (1055-1075, 2086-2207) | a mask of its own per layer (picked in the tab), or the one mask of all layers | target density, Add Layer in the tab, Apply Foliage, Reset Mask, mask resolution |
| Water brush (1086-1118, 2208-2300) | paint / Ctrl erase / dig | level from ground or a number, offset, bed slope and roughness, close bed, an Erase toggle, grid resolution, tessellation |
| Lakes and bodies (2317-2630) | none in the UI (`LandscapeEditSource::water()` holds the table) | bodies list, To Lake / Detach / Select Spline (`WaterLake` takes a terrain Entity), per-body Physics / Fog / Waves / Caustics, Clear All Water |
| Heightmap import that replaces the ground (2892-3003) | only the Stamp entity | Apply / Import file onto existing tiles |
| Setup: material, texture group, Apply Group Meshes / Foliage, resets, resolutions (1713-1916) | the Details section has pack, streaming, far image | everything else |
| Create form + grid preview + framing (1403-1612, EditorApplication.cpp:4946) | Generate / Import / Migrate in the Details section | the form still creates a `TerrainComponent`; flip it last, with step 10 (tests that click Create, the tutorial, a project path for the pack, grid and framing at (0, 0)) |
| Undo | yes: one editor step a stroke | water-table and setup edits are not strokes: they need their own step |

## Group mix and the foliage layers' own masks stay (owner, 29.11.)

Both were lost by a conversion: the scene's flag for the mix went with the `TerrainComponent` and the tool treated the share
layers as paint; a layer's mask stayed in the scene and was laid over EVERY tile (it repeated itself a tile apart); and the
migration normalised paint and shares in one sum, which halved both.

- **Group mix needs no new tile data.** The shares are weight channels 8..11 already. `LandscapeWorldComponent::mixBaseGroup`
  (scene, saved once it is on; -1 = off) says they are shares and which group the world was; the material is the mix material
  as before. `LandscapeTileTerrainParams::mixBaseGroup` makes a region terrain with `groupMix` on.
- **Foliage masks are a new tail of the tile** (`LandscapeTile.h`, flag bit 3, no version bump, an older reader stops before
  it): `u8 count`, then per mask `u8 id, u16 side`, one stream of `side²` bytes. `id` is `FoliageLayer::maskId`, given out once
  by `FoliageComponent::takeMaskId` and never again (`nextMaskId` only counts up: a removed layer's masks stay in the pack).
  Each mask keeps its own raster. A layer scatters with its own mask times the tile's mask of all layers.
- **Migration** (`planSceneLandscapeMigration` / `migrateTerrainToPack`): the masks are cut into the tiles at their raster
  (nearest, exact where a tile is a whole number of texels), ids are set on the layers when the pack is written, paint and
  shares are normalised apart.
- Tests: `test_landscape_store` (the tail byte for byte, a blob from before it), `test_landscape_scene_migration` (mix + two
  masks to a pack and back, a save), `test_landscape_edit` (a mask through a stroke, undo, back to unpainted).
- Not done: readers of tile weights that still take 8..11 as paint on a mixed world when the material is NOT drawing them
  (the fixed blend, the far weight painter, foliage rules by layer); the old masks are cut at `min(sizeX, sizeZ)`, so a
  terrain that is not square gets masks finer than it had on its long side.

## Create makes a tile world (29.11.)

`Create Landscape` (TerrainTools.cpp ~1598) builds the form's shape as before and hands it to `LandscapeWorldTools::startCreate`:
a pack in the project's `Content/Landscape/<scene>.hlp` (numbered when taken), tiles and spacing from the shape
(`landscapeGeometryForTerrain`), the landscape from (0, 0) to its size; the create grid and the framing follow. Test:
`test_landscape_world_ui` "Create Landscape makes a tile world…". With the default material (id 5) the ground is the fixed blend
(drawn headless on Metal); the button itself was not clicked in a running editor.

## Acceptance for the removal (step 11): NOT met (29.11.)

The plan's gate: Catania on the tile world against the old system, before anything is removed. Same project copy, old scene
(`StartupScene.before-tiles.hescene`) against the migrated one, the baseline's views (tile camera = old + 50 km), owner's
config, `scripts/he_perf_capture.py --warmup 900 --frames 120 --no-counters`, Metal, M5, mains, one run each:

| view | old GPU p50 | tiles GPU p50 | old fps | tiles fps | hitches old / tiles | RSS old / tiles |
|---|---|---|---|---|---|---|
| 1 (113 m up, looking along the ground) | 7.4 ms | 17.3 ms | 120 | 116 | 0 / 2 | 1340 / 2166 MB |
| 4 (2100 m up, looking down) | 33.7 ms | 21.5 ms | 114 | 49 | 3 / 7 | 1335 / 2175 MB |
| 5 (300 m up) | 7.3 ms | 14.2 ms | 120 | 87 | 0 / 23 | 1320 / 2120 MB |

(The owner's render settings go in as `--set`, RVT on: `he_perf_capture.py` writes its own config. A first run of this table
without them, RVT off, read 28.4 / 22.3 / 19.2 ms for the tiles and is void.)

On views 1 and 5 the tile world costs about twice the GPU time of the old landscape and 800 MB more memory, as the baseline of
26.11. had it. `--detailed` on view 1: G-buffer 6.1 ms (tiles) against 2.2 ms (old). Neither copy had a baked far image (the
owner's Catania has none either: `Saved/LandscapeFar` does not exist, the bake is Manual), so the tile ground beyond the atlas
runs the whole material. With the far image baked from the material (625 regions, 674 s, `HE_LANDSCAPE_FAR_BAKE_NOW=1`):
view 1 16.4 ms, view 4 16.6 ms, view 5 13.6 ms; G-buffer on view 1 5.8 ms. So the far image is not it.

**Where the time is:** the ground between the RVT volume and the atlas's edge. The tile RVT is ONE volume of at most 2048
pages a side at the project's finest texel (1.6 cm here: 4.2 km across, ~2 km around the camera); tiles are loaded to 8 km; the
far image (16-32 m texels) only draws beyond that. From 2 km to 8 km every fragment runs the whole landscape material, and at
a low camera that is most of the picture. The old landscape reads pages there: its RVT is segmented and covers all of it.
What closes it: a second, coarser RVT tier for the tile ground (e.g. 0.25 m texels: 65 km across), read where the fine volume
ends. That is renderer work on every backend's tile-ground draw (`SetRvtTileGround` is one rectangle and one consumer today)
and in `RvtLandscapeTiles.cpp`; not started. The old path is NOT removed while this stands.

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
  an undo step of their own). 2. Mountain drag area; heightmap import onto tiles. 3. A pack job that turns the group
  mix on for an existing tile world. 4. Flip Create, with step 10.
