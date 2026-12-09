# Landscape 3.0 Folge — Step 4: the Water tool paints pebbles (Water layer per group)

> **Merged into release/0.8.0 on 2026-12-08, changed on the way.** Water is weight channel **7** (on the
> second weightmap page), not 9: release uses channels 8..11 for the group shares of a mixed terrain. The tool
> finds the layer by its name, so only the channel number below is out of date. The mix material has no
> WetGround slice in its arrays and reads the small rock of its two groups for the pebbles instead.

## The pebble texture (2026-12-08)

Until then the WetGround slice of every group's arrays held `landscape_tex_gen`'s placeholder (a dark
checkerboard with a yellow orientation "L"), so painted pebbles showed a checkerboard with yellow flecks.
It now holds a real set, the same in all four groups:

* **Source:** Poly Haven "Dry River Pebbles" (`dry_river_pebbles`, author Amal Kumar, **CC0**), 2k:
  `_diff_2k.jpg`, `_nor_gl_2k.png`, `_rough_2k.jpg`, `_ao_2k.jpg`, `_disp_2k.jpg` (35 MB, MD5 checked
  against the Poly Haven API).
* **Staged** with `scripts/landscape-textures/stage_polyhaven.py <root> <staging> --size 2048`, `<root>/WetGround/`
  holding the five files: normal renormalised (mean |n| 0.988 before), height stretched 0.231..0.922 -> 0..1.
* **Packed** with `landscape_tex_gen <pack-dir> --pack <staging> --size 2048` (only `WetGround_*.png` staged:
  slice 4 of the arrays it writes is the pebbles, the other slices are placeholders and are not used).
* **Put in** with `scripts/landscape-textures/replace_slice.py <pack-dir>/T_Landscape_<Map>_Array.hasset 4
  <group array> 12 <out>` for the three maps of Mountains, Forest, Grassland and Desert (13 slices = 4 roles x 3
  variants + WetGround, so the WetGround slice is 12). The script checks that no other byte of the array moved.

The arrays are texture content, not in the repository: they come from the EngineContent server. The twelve
changed arrays have to be published with `content_sync_put put <EngineContentCache> Textures/Landscape/...`
from a build that has the SFTP endpoint compiled in (`cmake/EngineContentCredentials.cmake`). On 2026-12-08
`content_sync_put verify` found all twelve files on the server at the 13-slice size, but the server's
`manifest.json` (87 entries) listed only Mountains' old 5-slice entries and none of the group arrays, so a
client's sync does not fetch them. `put` uploads the files and merges their entries into the manifest.

## What this step adds

* A paint-only layer **"Water"** at weight channel **9** in all four groups' auto-landscape
  materials (`kAutoLandscapePaintLayerNames` ends `...\n\n\nPath\nWater`, `AutoLandscapePaintLayer::Water`,
  count 10). No further gap was needed after Path (step 3's reservation).
* **No texture of its own.** The graph is at `kMatMaxGraphTextures` (4: three arrays + Path's albedo), so
  Water reads the arrays' **WetGround slice (4)**, the one slice nothing read before, bombed like Grass/Dirt/Rock
  (seed 53, normal + mask from the same slice). A group's pebble photograph is therefore *packed into the
  WetGround slice* of that group's three arrays (step 6). Until then it shows the shared dark wet-ground
  placeholder (`landscape_tex_gen` kLayers `WetGround`, never retoned per group).
* Weight extraction: a third `LandscapeLayerBlend` (`wC`, Water alone, red channel); the three mix blends and
  the puddle-keep sum (`sumAll`) got the Water input, so painted pebbles also kill automatic puddles.
* The Water read sits behind a gate (`If` on the painted weight > 0), so unpainted ground does not pay the
  9 bombed taps. Water has no automatic rule.
* **Water brush** (`HE::water::brush`, `WaterBrush.cpp`): new `Params::pebbleLayer` (-1 = off) and
  `pebbleGroup`. Each paint dab calls `TerrainPaint::paintInGroup(layer, group)` over the brush's whole reach
  (radius + falloff, full strength) plus a bank half as wide again fading out (`kPebbleBankShare`); an erase dab
  calls the new `TerrainPaint::eraseLayer`, which hands only the Water weight back to layer 0 (painting layer 0
  would also thin out Grass/Dirt painted there). The eraser clears pebbles even when no water is left
  (the early return for an unallocated water grid comes after the pebble erase).
* **Editor** (`TerrainTools.cpp`, Water tab, section "Shore"): checkbox **Paint Pebbles** (`s_waterPebbles`,
  default **off**: opt-in as the step says), greyed with a hint when the material has no layer named "Water".
  The weight layer is looked up by *name* in the material's `graphLayerNames` (`waterLayerOf`), not hard-coded
  to 9, so a custom material with such a layer works and one without paints nothing. The group slot is the Paint
  tab's Active Group. Help entry `Landscape/Paint Pebbles##water`; `editor_help_audit.py --check` green.

## Weights travel

* Scene file: layer 9 lives in `layerWeights3` (`layerWeights3B64`); the new `test_water_brush.cpp` case
  "the weights save and load with the scene" round-trips all three pages after a pebble stroke.
* TerrainSync already ships `Weights3` (`TerrainSync.cpp:143`, `test_terrain_sync.cpp:202` paints layer 9 and
  compares host/client); the weights are sent from the grid bytes, not from the water body, so `brushBed`
  (not in the sync hash, `docs/water-brush-bed-2026-10-20.md`) does not matter for them.
* Undo: a stroke is one editor snapshot step (`snapshotNow`), which holds the weight pages with the water.

## Verified (macOS, M-series, Release)

* `he_tests` for `test_water_brush`, `test_terrain`, `test_landscape_groups`, `test_material_graph`,
  `test_auto_landscape_variants`, `test_terrain_tools_ui`, `test_terrain_mix_groups`, `test_terrain_sync`:
  238 cases, 297485 assertions, all green (includes the "shipped M_AutoLandscape*.hasset == builder" tripwire).
* New tests: pebbles off by default (no weightmap allocated); footprint + bank + sum 255; take from painted
  ground and erase only the pebbles (Dirt untouched, pebbles back to Auto); eraser works with no water left;
  mix-group share fed; scene round trip; `TerrainPaint::eraseLayer`; UI: Paint Pebbles checkbox + a drag +
  Ctrl-erase on the Forest material.
* Existing pins updated for the fourth bombed layer: 36 hex reads (72 `textureGrad`), 4 bombing grids, 6 layer
  blend nodes, WetGround slice now *read* by exactly the Water layer (6 sampler nodes).
* The four `M_AutoLandscape*.hasset` regenerated with `landscape_tex_gen EditorDeps/EngineContent/Materials
  --material [--group G]` (the generated `T_Landscape_*_Path_Albedo.hasset` it also drops into that folder were
  deleted: texture content is not committed).

## Not verified

* No live editor / no pixel check of the pebbles (the WetGround placeholder is a flat dark tone anyway).
  Metal/GL/D3D/Vulkan shader *compile* of the larger graph is covered by the existing cross-compile cases of
  `test_material_graph` (glslang GLSL/HLSL/SPIR-V), not by running a GPU.
* Linux/Windows: CI.

## Decisions taken / suggested

* Taken: Water reads WetGround (no 5th texture); opt-in default off; look up by name; footprint = brush reach
  plus 50 % bank; eraser = `eraseLayer`, not "paint Auto".
* Suggested for step 6: pack `ganges_river_pebbles` (Forest, Grassland) and `dry_river_pebbles` (Desert,
  Mountains) into slice 4 (WetGround; `autoLandscapeSliceSource` says slice `4*V`) of each group's
  Albedo/Normal/Mask arrays. `landscape_tex_gen` currently says "WetGround never packed" (`packGroupReal`,
  line ~837): that needs a `Water_*.png` input per group. Note WetGround is *shared* placeholder content so far.

## Handoff

* Files: `AutoLandscapeMaterial.h` (names, enum, comments), `AutoLandscapeMaterial.cpp` (`pebbles` read ~220, `wC`
  ~283, gate ~314, mixes ~420), `TerrainPaint.{h,cpp}` (`eraseLayer`), `WaterBrush.{h,cpp}` (`pebbleLayer`,
  `dabPebbles`), `TerrainTools.cpp` (`waterLayerOf`, `s_waterPebbles`, Shore section), `EditorHelp.cpp`.
* Next: step 6 packs the real pebble textures into the WetGround slice and checks the look; Thema 330 must keep
  channel 9 = Water.
* Trap: a local named `water` already exists further down `buildAutoLandscapeGraph` (the water ramp); the
  pebble LayerReads is called `pebbles`.

### On the tile world (2026-12-09, PR #254 after Thema 355)

* The single landscape's tools are gone in release/0.8.0, so the Shore section of `TerrainTools.cpp` went with them.
  The pebbles are now the Water tab's **Paint Pebbles** in `LandscapeWorldTools.cpp` (`tileWaterLayer`, the `waterPebbles`
  brush field, `case 10` of `brushInViewport`): the same `WB::Params::pebbleLayer` on the edit session's region terrain,
  whose commit writes all 12 channels back into the tiles. The group is the Paint tab's Paint Group on a mixed world.
* Path needs no code of its own on tiles: the Paint tab lists the material's layer names, so Path is its row 6.
* `HE_DUMP_AUTOLANDPAINT` lives in `DumpGroundWitnesses.cpp` now (track x -60..-30, disc at (-45, 14), inside the 128 m
  witness), painted on the terrain before the conversion to tiles.
* Test: `test_landscape_world_ui.cpp`, "Path paints layer 6, the Water brush's pebbles paint and erase the material's
  Water layer" (through `brushInViewport`, read back from the edited tiles).
