# One Landscape mode: every tool on tiles (topic 355, step 8, 2026-11-29)

Two tool sets existed: the Landscape mode (`src/HE_Editor/TerrainTools.cpp`, ~3000 lines, on a `TerrainComponent` entity) and a
smaller tile brush in the Details section (`LandscapeWorldTools.cpp`, on `HE::LandscapeEditSession`). This step moves the mode onto
the tiles. Part 1 is done; the table says what is left.

## Where each tool stands on tiles

| Tool (old mode, TerrainTools.cpp) | On tiles | Missing |
|---|---|---|
| Sculpt Raise / Lower / Smooth / Flatten / Roughen / Ramp (inline loops, 1176-1370) | yes, through `TerrainSculpt::apply` / `ramp` | rates may differ from the old inline code (not compared) |
| Mountain (drag area, Rect / Circle, preview, 1128-1175, 2667-2750) | a real drag (`growMountain`, 30.11.): centre where the button went down, radius to where it let go, one call on release | nothing (Rectangle, Seed, New Seed and the area's outline while dragging: done 3.12.; a Rectangle fills the ellipse inside it, as the generator does) |
| Paint layer (993-1045, 1966-2085) | yes, layers by the material's names; on a world with mixed groups the group is picked too (`paintInGroup`); Fill World With Layer and Mix Texture Groups on / off are jobs over every tile (4.12.) | Clear Paint has no row of its own: it is Fill World With Layer on the first layer |
| Foliage paint (1055-1075, 2086-2207) | a mask of its own per layer (picked in the tab), or the one mask of all layers; the layer rows (list, Add Foliage Layer, mesh, material, density), Erase Foliage Everywhere and Reset Foliage Mask (jobs) (4.12.) | mask resolution: a tile mask is made at the paint raster, no row |
| Water brush (1086-1118, 2208-2300) | paint / Ctrl erase / dig, level, offset, bed slope and roughness, close bed, Erase, Water Follows Slope, Water Flow From Slope, Tessellation (4.12.) | the grid resolution is the pack's (no row on purpose) |
| Lakes and bodies (2317-2630) | yes (4.12.): the bodies list, To Lake / Detach / Select Spline, per-body Physics / Fog / Waves / Caustics, Clear All Water, and the Spline tool's lake rows, through `WaterLake`'s `TileGround` hook and the water table (version 2) | see "Lakes on tiles: known limits" in the 4.12. handoff |
| Heightmap import that replaces the ground (2892-3003) | Import in the Details section (a pack made from the picture or the tile set) and the Stamp entity for a part of the ground | laying a picture over the WHOLE of an existing pack while keeping its paint and water: not built, nobody asked for it yet |
| Setup: material, texture group, Apply Group Meshes / Foliage, resets, resolutions (1713-1916) | material and texture group in Details; Apply Group Meshes, the material's foliage set (Apply Foliage) and Mix Texture Groups in the Setup tab (4.12.) | Reset Sculpting (a tile world has no procedural ground under the strokes to go back to), the two resolutions (they are the pack's geometry) |
| Create form + grid preview + framing (1403-1612, EditorApplication.cpp:4946) | Generate / Import / Migrate in the Details section | yes: the form makes a tile world (`TerrainTools.cpp` ~2162, `LandscapeWorldTools::startCreate`; test "Create Landscape makes a tile world") |
| Undo | yes: one editor step a stroke; a water-table edit is a step of the session too (4.12.) | a job over every tile is not undoable (the session ends with the pack it replaces); the help of each says so |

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
**The second RVT tier (built 29.11., Metal).** `RvtLandscape::TileGround::far_`: a second volume around the fine one, texel =
the fine one's times the smallest power of two whose square reaches the store's load radius from any quarter (0.125 m and
32 km across here), its own consumer (`TileRvtConsumerFar`, the same graph), moved with the camera by `moveVolume`.
`IRenderer::SetRvtTileGroundFar` + `Capabilities::landscapeRvtFarTier` (Metal: `TakeRvtTilePatchesFar`): of the patches the fine
tier leaves, those wholly inside the far rectangle (the volume cut to 0.75 x the load radius around the camera) read it.
`HE_RVT_FAR_TIER=0` is the A/B, `HE_RVT_TIER_LOG=1` logs how much ground each tier draws. Other backends: default no-op,
they draw as before.

Per-pass GPU times (`--detailed`: one command buffer a pass, exclusive; the whole-frame `gpuMs` of a `--no-counters` run read
8.5 ms and 16-17 ms for the SAME tile configuration on different runs and is no measure here). p50 over 120 frames, ms:

| view | old: G-buffer / all passes | tiles, one tier | tiles, two tiers |
|---|---|---|---|
| 1 (113 m up) | 2.24 / 4.92 | 5.77 / 8.44 | 5.27 / 7.85 |
| 4 (2100 m up) | 5.06 / 8.42 | 14.14 / 14.97 | 9.14 / 9.91 |
| 5 (300 m up) | 2.33 / 4.94 | 8.16 / 10.62 | 6.44 / 8.89 |

"All passes" is not like for like: the old scene runs GI shadows and reflections (2.4-2.9 ms: its chunks are meshes), the tile
scene shows neither pass. Pictures with the tier on and off (view 1, 1936 x 1056, every second pixel): mean difference 0.29
levels, 0.3 % of the pixels off by more than 16 (the clouds drift between runs).

**What is left is geometry, not shading.** At half the render scale (a quarter of the pixels) the old G-buffer goes 2.24 ->
0.79 ms, the tiles' 5.27 -> 3.75 ms: about 3.3 ms of the tile ground do not depend on the pixels. View 1 draws 241 patches of
65 x 65 vertices (1.0 M vertices, 2 M triangles) where the old Catania draws 390 k triangles: its height field is 1025
samples over 100 km (97 m apart), the tiles' is 2 m. Each vertex does up to 11 `heightAt` (morph and two normals), each a
slot-table fetch and a height fetch (`kLandscapeMaterialVertexHead`). Not done: one slot fetch a vertex instead of one a
sample (most samples of a vertex lie in its own tile); whether the patch density (`rangeFactor`, 64 cells) can come down
on flat ground. With `HE_RVT_TIER_LOG=1` view 1 reads: fine 4.5 km², far 35 km², material 3107 km² (the ground to the
horizon, most of it beyond the atlas, where the far image answers).

Followed up the same day:
- One slot fetch a vertex (`heLsVTile` / `heLsVSlot` in `kLandscapeVS`): 5.27 -> 5.19 ms on view 1. Kept, but it is not it.
- Fewer patches (`HE_LANDSCAPE_RANGE_FACTOR`, default 6): factor 4 -> 4.53 ms (139 patches), factor 3 -> 4.12 ms (95 patches)
  on view 1; 4.91 / 4.28 ms on view 5 (6.37 at 6). So of view 1's 5.2 ms about 2 ms follow the pixels (the old ground: 1.9),
  1.7 ms the vertices, and 1.5 ms neither; the last part is not found. **Corrected below: there is no such part.**
- **The two frames are not the same pipeline.** Pass by pass on view 1, old / tiles: GBuffer 2.24 / 5.19, Scene 0.00 / 1.99,
  Reflections 1.44 / 0, GIShadow 0.58 / 0, SSRComposite 0.26 / 0, GIAccel 0.21 / 0, Shadow 0.16 / 0.31, Bloom 0 / 0.28. Same
  config (checked in both logs); the old scene builds a GI probe grid ("900 probes"), the tile scene never does: on a scene whose
  only ground is the tile world the ray-traced GI does not run on Metal, and the frame takes the path without it. That is a
  missing feature of the tile world here (the plan's gap 3), and it makes the totals above incomparable.

**GI on a tile-only scene (fixed 29.11., Metal).** Three early returns asked for a mesh in the scene: `EncodeGIAccelBuild`
(no ray structure, so no GI shadow and no reflections), the GI pre-pass (`m_sortedIndices.empty()`) and `EnsureGIProbeGrid`.
They now also go on for `RenderWorld::tileLandscapeBounds` (the whole tile world, origin-relative, set by
`extractLandscapeGiHeightfield`); with no mesh the probe grid is fitted to that box, as the old one is to its chunks (both:
900 probes, 8487 m apart on Catania), so it never refits while the camera moves. `landscape_gpu_check`: "the ground alone, GI
on" (judged on Metal only). Not done: the software ray path (`EncodeGISwAccelBuild` has no height clipmap) and the same three
gates on GL / Vulkan / D3D11 / D3D12. Pictures of GI on against off on the flat sand of views 1 and 4 show no pixel off by more
than 6 levels: nothing casts there; a ridge at a low sun was not shot.

Like for like now (both with GI; p50 ms, view 1 / 4 / 5): G-buffer old 2.24 / 5.06 / 2.33, tiles 5.56 / 9.64 / 6.73; the
timed passes together (not the frame: no Scene, Bloom or SSAO bucket in these runs) old 4.92 / 8.41 / 4.94, tiles 8.47 /
12.61 / 9.46. The tile scene's GIShadow is 1.0 ms where the old one's is 0.55-1.0.

**What was done about it (29.11. night; `962b9e3f2`, `e54690303`).** Two causes, not one: the triangle count AND the RVT
feedback write (the paragraph below names only the first).
1. *Flat ground coarse* (`LandscapeRelief.h`, `LandscapeNodeFlat`, `LandscapeRuntime::setReliefLod`): a height error per tile
   and level (the level-0 samples against the level's triangulated lattice), made in the store's load job. A node of level
   1..tileLevels whose tiles are all within one stored height step (at least 2 cm) is drawn whole from every distance in
   its range: a property of the data, never of the camera, so nothing pops. Such a patch and what touches it carry
   `skirt` (six more vertex rows, `LandscapePatchMesh::skirtIndices`, pushed down a quarter cell by the vertex stage).
   On for a renderer with `Capabilities::landscapeSkirts`: Metal only. `HE_LANDSCAPE_RELIEF_LOD=0` / `HE_LANDSCAPE_SKIRTS=0`.
   The tiers now take a patch QUARTER by quarter (`TakeLandscapeQuadrantsInside`): by the whole patch a 1 km flat node
   crossing the fine rectangle fell to the far tier as a whole; the far tier starts 1.6 km out as before.
2. *The feedback write* (`MaterialShaderLibrary.cpp`, Metal): a fragment that writes the feedback buffer has a side effect,
   so its depth test came after it and it ran for everything rasterised. `layout(early_fragment_tests)` for a fragment
   with `heRvtSample` and no `discard` / `gl_FragDepth`; `HE_RVT_FEEDBACK_EARLY=0` is the A/B. Same pages reported (tiles,
   view 1: 127 wanted against 129). Vertical faces no longer report (`RvtLookup.h`, the two derivatives on one line: the
   skirts asked for the finest mip along every edge, 292 pages wanted against 131); `HE_RVT_FEEDBACK_VERTICAL=1` on Metal.
   The four group materials are regenerated (the lookup's text is in them); `M_AutoLandscape_Mix` is NOT (`--mix` rewrites
   its arrays) and ships the old lookup text.

G-buffer bucket, owner's settings with GI, p50 ms, old / tiles before / tiles now: view 1 2.05 / 5.56 / 2.99; view 4 4.40 /
9.64 / 7.84; view 5 2.13 / 6.73 / 3.55. GI off, view 1, step by step: 5.16, relief 3.39, + early tests 2.71 (relief off +
early tests 3.96). Step 20's flight (`fly_tiles.json`, 300 m/s): frame work p50 7.9 -> 7.75 ms, p95 17 -> 14.1, sharpness
2.159 -> 2.160. **Catania's tile world is exactly flat** (range 0..1 m, error 0 at every level): it is the best case for
1.; hills get nothing from it (`test_landscape_runtime`: 123 patches either way) and all of 2.
3. *The far tier reaches the store's keep radius* (`RvtLandscapeTiles.cpp`, `tileGroundTables`; it stopped at 0.75 of the
   load radius, and from there to the atlas's edge every pixel ran the whole material). `HE_RVT_FAR_REACH=0.75` is the A/B.
   G-buffer with GI, before / after: view 1 2.99 / 2.88, view 4 7.84 / 6.05, view 5 3.55 / 3.25 (old: 2.05, 4.40, 2.13);
   pages resident 429 -> 453 on view 4. Step 20's flight: p50 7.8 both, p95 13.7 -> 14.5 ms (two runs each: more far pages
   painted while flying), sharpness 2.162, no frame-to-frame jump. A flight over the scratch world with snow and rock at
   2500 m: no jump either; the same frame with the old and the new reach differs by fine grain in the ring that changed
   hands (max 31/255, 2 % of the pixels over 8): the seam between pages and the material in place, now 9 km out instead of 6.
   `M_AutoLandscape_Mix` is regenerated too (`3077eaea1`).
Still open: view 4 is 1.65 ms over the old ground, about 1.2 of it vertices (145 patches from 2 km up: the levels above
the tiles are still picked by distance; a relief rule for them needs the coarse world's own error and its agreement with
the tiles, not started). Acceptance for the removal is NOT met.

**Where the tile ground's time is: its triangles are too small (found 29.11. late).** The runs at a low render scale below
are NOT a measure: the Shadow bucket, whose work does not change with the scale, reads 0.4 ms at scale 1 and 0.9-1.1 at 0.25
(a light frame runs every bucket slower), so the "fixed 0.8 ms" is that multiplier. Measured instead at scale 1 with
`HE_LANDSCAPE_SCISSOR=<bits>` (the named draws shade ONE pixel, their vertices are still worked: 1 material, 2 fine tier, 4
far tier), GI off, Shadow as the control in every run:

| view 1, range factor | G-buffer | of it vertices | of it pixels |
|---|---|---|---|
| 6 (default, 241 patches) | 5.15 | 1.28 | 3.87 |
| 3 (95 patches) | 4.12 | 0.65 | 3.47 |
| 1.5 | 3.08 | 0.31 | 2.77 |
| old landscape | 1.85 | | |

- By tier at factor 6: fine tier's pixels 3.0 ms, far 0.5, material 0.26 on view 1; far 4.9, material 2.75, fine 0.5 on
  view 4 (9.09 ms, 1.41 of it vertices; old 4.32).
- The fragment program is the old one's: the two consumers' `main` differ in the weight reads and the far-image test only,
  `heRvtSample` is the same text (dumped and diffed). The same program costs twice as much a pixel because of what it is
  drawn with: 2 m cells seen flat from 113 m are thinner than a pixel, every pixel's 2 x 2 quad is shaded once for each
  triangle that touches it. The pixel share falls as the cells grow and has not reached the old ground at factor 1.5.
- So of the 3.3 ms over the old ground on view 1, about 1.3 are vertices and about 1.6-1.9 the quads shaded again; both are
  the triangle count. The fix that shows nothing is a level picked by RELIEF (flat ground coarse), not a cheaper shader:
  a height error per node (tile mips against level 0, the coarse raster above), the quadtree stops where the error is
  under a pixel, and skirts (or an edge rule) for the T-junctions that leaves between neighbours. Shared code and five
  vertex shaders: its own step. The range factor alone is a quality setting (the owner's call).

*Earlier reading, kept for the numbers; its conclusion is superseded by the paragraph above.*
**The "1.5 ms neither": narrowed to a fixed 0.8 ms, cause not found.** All with GI off, "GBuffer" bucket (which also holds
decals, the tile resolve and the velocity pass), p50 ms:
- Without the ground in the passes (`HE_LANDSCAPE_PASSES=0`) the bucket is 0.06 ms: all of it is the ground's draws.
- View 1, render scale 1 / 0.5 / 0.25: tiles 5.15 / 3.13 / 2.99, old 1.85 / - / 0.64. About 3.0 ms do not follow the pixels.
- View 1 at scale 0.25, range factor 6 / 4 / 3 / 2 (241 / 139 / 95 / 63 patches), two runs each: 2.93 2.88 / 2.52 2.53 /
  2.32 (and one 5.54) / 2.08 2.04. That is 0.0047 ms a patch (1.1 ms for 241) on an intercept of 1.8 ms.
- The same spot looking straight down (7 patches): tiles 1.29 at scale 0.25 and 3.39 at scale 1, old 0.50 and 2.60. So
  **0.8 ms of the tile ground are there with next to no vertices and at any resolution.**
- Ruled out at scale 0.25, range factor 2: TAA / velocity off 2.18 (base 2.01), far image off (`HE_LS_FAR=0`) 2.04; RVT off is
  worse (2.90). Not done: timing the G-buffer encoder apart from the resolve and velocity, an Xcode GPU capture.
- View 1 then reads, tiles minus old (3.3 ms): 0.8 fixed, 1.1 the patches, about 0.8 more for the pixels, 0.6 not placed.
- One capture in ten of this bucket reads 2.6 ms high (5.17, 5.54): take two.

**Why a million vertices.** The old Catania is one height field of 1025 samples over 100 km: 97 m cells, drawn as chunk
meshes with their LODs, 390 k triangles on view 1. The tile world stores 2 m cells (the coarsest spacing offered; the
conversion resampled) and draws CDLOD: a patch is always 65 x 65 vertices, and the level is picked by DISTANCE alone
(`rangeFactor` 6: a patch splits when the camera is nearer than 6 times its size), never by how much relief the data has. Each
ring of levels then has about the same number of visible patches, and ten levels (2 m to 16 km patches) make 241 patches =
1.0 M vertices on flat sand as on a mountain. The old mesh has 50 times less detail to draw; the tile ground draws screen-space
density the data does not need there. Levers, none taken: a lower range factor (4: 139 patches, 4.5 ms; a quality setting),
or a level picked by the tile's stored height error (needs the error per node and CDLOD's neighbour rule kept).

The old path is NOT removed: the tile ground costs 1.9 to 2.9 times the old G-buffer.

## Handoff (relief level and feedback cost, 29.11. night)

- **Commits:** `962b9e3f2`, `33dd81fb8`, `e54690303` on `claude/landscape-one-system` (rebased onto the Windows commit
  `cea4c2691`). Step 11 stays **blocked**: acceptance not met on view 4.
- **Files:** `LandscapeRelief.h/.cpp` (new), `LandscapeQuadtree.h/.cpp` (`LandscapeNodeFlat`, `flat` / `skirt`),
  `LandscapePatchMesh.*` (skirts), `LandscapeRuntime.cpp` (`setReliefLod`, the flat rule ~line 480), `LandscapeStore.cpp` (load
  job), `MetalLandscape.mm` (skirt draws), `MetalRenderer.mm` (`TakeLandscapeQuadrantsInside`, `HE_LANDSCAPE_SCISSOR`),
  `LandscapeShaderSource.h` (`lsWorldRel`) + `MaterialShaderLibrary.cpp` (`kLandscapeMaterialVertexMain`, early tests),
  `RvtLookup.h`, `EditorApplication.cpp` / `GameApplication.cpp` (the switch), `EngineCheck.cpp`.
- **Verified:** ctest landscape|rvt|terrain|material|shader 57/57 (new: `test_landscape_relief`, three cases in
  `test_landscape_quadtree`, one in `test_landscape_runtime`); `landscape_gpu_check --only metal` exit 0 with "relief level:
  143 patches by distance, 21 by relief; 0 px differ by more than 8/255, 0 opened"; captures and the flight above.
- **Not verified:** that the skirts are needed (the same frame without them also opens 0 px: no positive control); ground
  with relief BESIDE flat ground in a real scene; eye-height pictures; the old landscape's picture after vertical faces
  stopped reporting (its wanted pages went 301 -> 95; its copy draws white under `he_flythrough`, so no picture); edits of a
  tile (the relief is then measured on the main thread); other backends (they do not turn the relief level on; the changed
  lookup text and `kLandscapeMaterialVertexMain` compile for them, CI run 46317085929 not read).
- **Traps:** `--detailed` buckets must not be compared across render scales (Shadow bucket as control). Never cut code with a
  script: a removed probe took `m_pendingTable` with it and the ground drew from the far image, looking right and costing 2 ms.
  The Windows commit's `RvtTilePatches.h` splits by whole patch; right as long as those backends have no relief level.
- **Next:** 1. view 4: let the far tier reach the atlas's edge (or the far image take over there) instead of the in-place
  material. 2. skirts + the switch on D3D / Vulkan / GL (`landscapeSkirts`), with the quarter split in `RvtTilePatches.h`.
  3. a positive control for the skirts (a pack with noise at the tolerance). 4. `M_AutoLandscape_Mix` regenerated.

## Handoff (step 11's measurement and the Metal GI, 29.11. evening)

- **Commits:** `c40517784` + the one with this section. Step 11 stays **blocked** (acceptance not met), step 8 open (below).
- **Done:** GI on a tile-only scene on Metal (`MetalRenderer.mm` `EncodeGIAccelBuild`, the GI pre-pass, `EnsureGIProbeGrid`;
  `RenderWorld::tileLandscapeBounds` from `RenderExtractor.cpp` `extractLandscapeGiHeightfield`).
- **Verified:** `landscape_gpu_check --only metal` OK with the new "ground alone, GI on" line (it witnesses the probe grid
  only; no run without the fix as a control); `--detailed` captures show GIAccel / GIShadow / Reflections on views 1, 4, 5.
- **Not verified:** a picture in which GI changes a pixel of a tile-only scene (flat sand: none does); the floating origin
  moving under the grid (the signature now carries the box, not exercised); other backends.
- **Trap:** the lines on the ground in `he_flythrough` frames are the editor's grid (`--set ViewportGroundGrid=false`).
  `he_flythrough` starts from an EMPTY config: GI is off unless set.
- **Measuring trap:** never compare `--detailed` buckets across render scales; print the Shadow bucket beside every number
  and compare only runs where it agrees. `HE_LANDSCAPE_SCISSOR` (`EncodeLandscapeGBuffer`) splits vertices from pixels.
- **Next:** 1. the level of a patch from its height error, with skirts (see "its triangles are too small"); or the range
  factor as a quality setting (owner's call). 2. the three GI gates on GL / Vulkan / D3D.

## Handoff (step 8, earlier the same day)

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

## Handoff (step 8, Mountain's drag area, 30.11.)

- **Topic / step:** 355, step 8 (id 1874). Still **open**: this closes the Mountain row of the table above; water/lakes
  (blocked on topic 232, still open) and the Create-form flip (step 10) are not touched.
- **Done:** on a tile world, Mountain now marks its area the way the single landscape's does: press marks the centre, the
  formation grows once on release in a circle out to where the button let go — not a one-click bump in the brush's own
  radius. `growMountain` (`LandscapeWorldTools.cpp`, new, static, right before `brushInViewport`): reads `e.rampFrom`
  (already captured at press for every tool) against `e.mountainEndWS` (new field, tracked each held frame while
  `e.tool == 7`), skips a plain click (< 1 m), re-`focus()`es the session on the drag's own centre and radius (not the
  brush's small per-frame reach), builds the `TerrainGenerate::Area` from the session's *actual* post-focus centre (never
  assumes it lands exactly on the request — same pattern the per-dab code already uses), then `TerrainGenerate::mountain`
  + `commit()` + the path splines, unchanged from before. `focus()` failing (drag too big for one editing region) sets a
  status line instead of crashing or silently losing the stroke (the trap named in the assignment).
  Intentionally not ported: the Rectangle shape (the tile UI has no shape picker at all; Circle is what the hint text
  already describes as "drag from the centre out to the rim") and the ground-following outline preview (UI polish, not
  needed for the acceptance: "Mountain drag works").
  Deliberately NOT changed: the undo snapshot stays at press (unconditional, shared by every tool here already) rather
  than moved to release-with-a-real-change like the single landscape's; a plain click now takes one harmless no-op undo
  entry instead of none at all. Smaller diff, and `EditorUndo`/`LandscapeEditSession::endStroke()` already no-op cleanly
  on an empty stroke (checked in `LandscapeEdit.cpp:715`).
- **Files touched:** `src/HE_Editor/LandscapeWorldTools.cpp` (`growMountain`, `EditState::mountainEndWS`, the stroke-end
  block, the Mountain branch of `brushInViewport`), `LandscapeWorldTools.h` (+`setTool`, a narrow test/headless-witness
  seam matching the existing `setStampToolFile` / `paintLake`: `e.tool` has no UI-independent setter otherwise, and the
  tile system's tool picker is a combo box, not the single landscape's segmented buttons, so driving it from a test would
  have been the bigger diff), `tests/test_landscape_world_ui.cpp` (+1 test case), this doc.
- **Verified:** `he_tests` full suite 6665/6665 (was 6664/6664 before this step; +1 new case, 0 regressions), help audit
  0 open. New test ("the Mountain tool grows a formation in the dragged area on release, not on the click") drives the
  *real* `brushInViewport` with simulated mouse frames on a 4×4-tile procedural world: a click (press+release, same
  pixel) takes one undo entry but `rt.edits()->editedKeys()` stays empty; a ~60 m drag (press, move 20 px, release)
  takes one undo entry, edits ≥1 tile, and a fresh probe session (never the brush's own — a session that already fits a
  query keeps its cached region, which would hide an undo done through another session) reads the ground near the press
  point more than 10 m higher; `undo.undo()` reverts both the edited-tile count and the height.
- **Not verified:** a real in-editor visual witness (`HE_DUMP_LIVE` or similar) — there is no existing headless-dump hook
  for driving Mountain by mouse in a running editor (unlike water's `HE_DUMP_WATERBRUSH`), and building one was out of
  this step's scope; the UI-integration test above (real `brushInViewport`, real `LandscapeEditSession`, real
  `EditorUndo`) is the weaker substitute, named here as the rule asks. Also not verified: a drag large enough to hit
  `focus()`'s "too large" path (the status-line branch); Rectangle shape (not built, see above); other backends (this is
  editor-only UI/logic, same code path on every backend, not re-run per backend).
- **Perf:** not measured (UI-layer code, no hot path; `growMountain` runs once per Mountain release, not per frame).
- **Reuse:** no new engine code — `TerrainGenerate::mountain`, `LandscapeEditSession::focus/commit`, `SplineEdit` are
  exactly the calls part 1 already had, just moved from "fire on press" to "fire on release" and driven by the real drag
  distance instead of `e.radius + e.falloff`.
- **Next steps:** unchanged from the list above, minus Mountain. Water/lakes still wait on topic 232.

## Handoff (release merge, step 8's brush rows, 3.12.)

- **Topic / step:** 355. The topic stays **open**: steps 8 (1874), 10 (1876), 11 (1877) and 16 (1882) are open.
- **Branch / commits:** `claude/landscape-one-system`: `f9c7aabe8` (merge of `release/0.8.0`, 204 commits), `73ab9f80c`
  (brush rows) + the commit with this section. No PR yet (base would be `release/0.8.0`).
- **Merge:** conflicts in `EditorApplication.cpp` `OnInit` (both kept), `VulkanRenderer.cpp` (release's `worldSampler()`,
  this branch's 11 landscape rows), `tests/CMakeLists.txt` (both kept) and the five `M_AutoLandscape*.hasset`: those are
  regenerated from the merged graph (`landscape_tex_gen <dir> --material [--group G]`, and `--mix` into a scratch folder,
  only its material copied: `--mix` rewrites the fat arrays otherwise). No `--displacement`, as shipped before.
- **Done (step 8):** `LandscapeWorldTools::Brush` (the tabs' settings, public so a test sets them): Mountain Seed / New
  Mountain Seed / Mountain Shape (Rectangle = corner to corner) and the area's outline while dragging; Foliage Target
  Density; Water: Erase Water, Water Level from Ground / Water Level / Water Level Offset, Water Bed Slope, Water Bed
  Roughness, Close Water Bed on Erase. `LandscapeWorldTools.cpp` (`drawModeTab`, `growMountain`, `brushInViewport`),
  `EditorHelp.cpp` (11 entries, "Tile Landscape/…").
- **Verified:** ctest 420/420 after the merge; `test_landscape_world_ui` 11/11 with the new case (same seed = same
  mountain bit for bit, another seed differs, a Rectangle drag along one axis grows nothing and a diagonal one does, target
  0.5 leaves the mask at about half and 0 empties it, a typed water level is the body's level, the Erase switch takes cells
  away and labels the step "Erase Water"); help audit green; `landscape_gpu_check --only metal` and `--only gl` exit 0; Catania view 5 at
  (70 000, 300, 70 000), owner's settings (the log says "scene pass mode → deferred", GI and RVT on, the deployed
  materials are the regenerated ones): 0 solid-dark px (`dark_px.py`), picture looked at.
- **`landscape_gpu_check --only vulkan` exits 1 on this Mac (MoltenVK), 3 runs of 3:** "forward, the ground drawn with a
  material": "the ground looks the same with the level by relief: 12001 px" (twice also the known "layer 1's square").
  The relief picture itself is right (0 px from the deferred one, which passes); what is off is the by-distance shot taken
  right after the painted scene. My reading, not proven: that first forward shot is the frame before (the far-image doc
  has the same pitfall for "layer 1's square"). Not known whether it predates the merge: the Mac never ran this check on
  Vulkan after the skirts came to it (`0a963692b`); Windows reported it green on a real GPU. Not fixed.
- **Not verified:** the new rows in the running editor (headless brush only; the outline and the panel rows were not
  looked at as pictures); bed slope / roughness / Close Bed through the viewport (passed through to `WB::Params`, not
  asserted); any backend but Metal after the merge (CI decides Linux / Windows); **step 11's table was NOT measured
  again**: the Mac was on battery and `/tmp/he_base_catania` is gone. The owner's Catania is a tile world already
  (`Content/Landscape/StartupScene.hlp`, old scene beside it), so the copy needs no `migrate` tool any more.
- **Step 16, what is left:** only the RVT page-table upload cost on OpenGL and Vulkan, on NN-WS03 (far image from the
  material: done there, `cea4c2691`). Not runnable on the Mac.
- **Step 8, what is left** (table at the top): lakes and bodies (bodies list, To Lake / Detach, per-body settings, Clear
  All Water; `WaterLake` takes a terrain Entity; topic 232 touches the same code and has not moved since 20.11.); Paint:
  Fill With Layer and the mix switched on / off for an existing world (pack jobs); Foliage: Add Layer in the tab, Apply
  Foliage, Reset Mask, mask resolution; heightmap import onto existing tiles; the Setup tab's rows; water grid resolution
  and tessellation; undo steps for water-table and setup edits.
- **Next steps:** 1. owner: lakes on tiles now, or after topic 232? 2. step 8's pack jobs (Fill, Reset Mask, mix on / off:
  one job shape, `LandscapeBuildJob`). 3. step 10 with the Create flip. 4. step 11's table on mains
  (`he_perf_capture.py`, views 1 / 4 / 5, far image baked), then the owner's call on the removal. 5. NN-WS03: step 16's
  measurement, the camera-relative ground (`92eed7b20`) on the four other backends.
- **Step 10, sized (3.12.):** done here: the tutorial counts a tile world as a landscape (`TutorialPanel.cpp` `sample`:
  since Create makes a tile world its landscape step never ticked) and a new lake spline is grouped under the tile landscape
  (`OutlinerPanel.cpp` ~159). Built, the outliner / tutorial / landscape tests pass (37/37); neither line has a test of
  its own and neither was clicked in the editor. What is left of step 10 is lakes again: the script API's
  `World.Water.*` (`EngineApi.cpp` 1483-1700, `landOf` wants a `TerrainComponent`) and the spline tool's lake rows
  (`SplineTool.cpp` 260, 364) go through `WaterLake`, which takes a terrain entity; and the MCP terrain tools
  (`terrain_info` now lists a tile world under `tileLandscapes` and a terrain tool on one says what it is, test in
  `test_mcp_tools_terrain`; the editing is not done: `McpToolsTerrain.cpp`, 12 places: every tool copies `*r.tc`, edits and writes back; on tiles that is an
  `LandscapeEditSession` region). Viewport picking and vertex snap name the terrain only to skip its mesh; a tile world
  has no mesh entity, nothing to do there.

## Handoff (lakes on tiles, 4.12.)

- **Topic / step:** 355, step 8 (1874) still open (pack jobs, foliage rows, heightmap import, Setup rows); 10, 11, 16 open.
- **Branch / commits:** `claude/landscape-one-system`: `67983d5d0` (merge of `release/0.8.0`, no conflicts, no asset
  regeneration needed), `ee9d58506` (lakes), `cb2ed7756` (ids, undo, panel test) + the commit with this section. No PR yet.
- **Done:**
  - `LandscapeWaterData.h/.cpp`: water table version 2. A row carries `sourceSpline`, `flowAuto`, `stream`, `streamDepth`,
    `brushBed`, `digsBed`, `dugDepth`, `dugBank`, `polygon` (absolute metres) and the table a `nextId`. A table without any
    of it is still written as version 1; 1 and 2 are read. `landscapeBodyFromTable` / `ToTable` / `landscapeWaterBodyEq`.
  - `WaterLake.h/.cpp`: `TileGround` hook (`acquire`, `commit`, `table`, `locate`) + `setTileGround`; every entity-level
    lake action (`create`, `reshape`, `dig`, `setLevel`, `remove`, `convertBody`, `linkOf`, `landscapeUnder`, `whyNot`,
    `plan`, `syncSplines`) runs on a tile world through the edit session's region. The pure functions are unchanged.
  - `LandscapeEdit.h/.cpp`: the water table is part of a stroke's undo step; `setWaterTable` is a table-only step; a body
    gone from the region at commit leaves the table. `LandscapeEditSource::setWaterTable` raises `nextId` when rows leave.
  - `LandscapeWater.cpp`: the running water rebuilds (on its job, not the frame) when the table or a tile under it changed.
  - Editor: `LandscapeWorldTools.cpp` `installLakeGround`, `waterStandIn` / `waterStandInDone` (the table as a cell-less
    `TerrainComponent`), `drawTileWaterBodies`; `TerrainTools.cpp` `drawWaterBodies(ctx, tc, terrainEnt, tiles)` is the old
    mode's Water Grid / Bodies / Clear All Water block, shared; `SplineTool.cpp` lake rows and clipping rows use the stand-in.
- **Verified:** ctest 423/423; help audit green; `landscape_gpu_check --only metal` exit 0 (6 OK), `--only gl` exit 0
  (6 OK, 3 NOT CHECKED: no GI below GL 4.3). Tests: `test_landscape_water.cpp` (v1 stays v1, v2 round trip, every
  truncation refused), `test_landscape_edit.cpp` (lake kept across regions and the edits file; Create Lake / follow / To
  Lake / Remove on tiles; undo and redo of a moved lake add no step; an id is given out once),
  `test_landscape_world_ui.cpp` (stand-in: untouched = no step, a change = one step, undo, stale stand-in writes nothing;
  the Water tab drawn with a lake row, picture looked at).
- **Not verified:** nothing was clicked in the running editor (no button of the bodies panel or the Spline tool's lake
  rows is pressed by a test on tiles; the actions behind them are tested at the `WaterLake` level); the water of a tile
  lake as a rendered picture; streams of topic 232 on tiles (the table carries them, nothing reads `stream` at run time
  that was checked); Windows / Linux: CI run 47301208917 was started on `cb2ed7756`, result not read here.
- **Lakes on tiles: known limits** (each has a `shortcut:` comment where it lives):
  1. A lake wider than one editing region (`kLandscapeRegionMaxResolution`) is refused with a sentence.
  2. A row that leaves the table leaves its cells in tiles the region did not hold (Clear All Water empties only the
     table; a removed lake wider than the region). They draw no water and their id is never given out again (`nextId`),
     but they stay in the pack until a pack job clears them: that job is the first user of step 8's job shape.
  3. Ground patches (`water::Body::groundPatch`) are not in the table: "Close Bed" and lifting an old bed work only while
     the same region is held.
  4. The tile sync's fingerprints are a process-global map (`g_tileSyncKeys`), cleared by `setTileGround`; the first
     sight of a spline only records.
- **Next steps:** 1. step 8's pack job shape (`LandscapeBuildJob`): clear ownerless water cells, Fill With Layer, Reset
  Mask, mix on / off, heightmap import onto tiles; foliage rows; Setup rows; the stream brush rows. 2. step 10: MCP
  terrain tools through a session region (`McpToolsTerrain.cpp`, 12 places), `World.Water.*` (`EngineApi.cpp`
  1483-1700), the Create flip. 3. step 11's table on mains at the next quiet moment (it does not depend on 8 / 10),
  then the owner's call. 4. step 16 on NN-WS03.

## Handoff (step 8 closed: jobs over every tile, Setup and Foliage rows, 4.12.)

- **Topic / step:** 355. Step 8 (1874) is **done** with this; 10 (1876), 11 (1877), 16 (1882) open.
- **Commits:** `1cc6d4278` (jobs), `8961272e6` (stream switches), `92b0af3f8` (Setup), `eff467301` (Foliage rows) + this one.
- **Done:**
  - `LandscapeEdit.h/.cpp`: `landscapePackBakeEdits(pack, edits, error, change, progress)` is also a job over every tile;
    the changes `landscapeFillLayerChange`, `landscapeFoliageMaskChange`, `landscapeGroupMixChange`,
    `landscapeDryOwnerlessWaterChange`.
  - `LandscapeWorldTools.cpp` `startPackJob(world, label, change, table, done)`: saves the edits, rewrites the pack beside
    itself on the build thread from an overlay of its own, removes the edits file, `pump` runs `done` and opens the pack
    again. While it runs `drawModeTab` shows a progress line and `brushInViewport` takes no stroke.
  - Rows: Fill World With Layer (Paint), Erase Foliage Everywhere / Reset Foliage Mask and the layer rows (Foliage),
    Water Follows Slope / Water Flow From Slope (Water), Apply Group Meshes / Apply Foliage / Mix Texture Groups (Setup);
    Clear All Water starts the job that dries the tiles. `TerrainTools.cpp`: `applyGroupMeshesRow`, `foliageSetRows`,
    `foliageLayerRows` are the old mode's rows as functions, used by both.
- **Verified:** ctest 423/423, help audit green. `test_landscape_edit.cpp` "…a job over every tile" (fill with and
  without mix, the mix on and off, the masks, drying, cancel leaves the pack); `test_landscape_world_ui.cpp` (the job end
  to end on a generated pack: edits baked, file gone, runtime reopened, `done` only after the write; stream switches
  reach the table; Setup and Foliage tabs draw). CI 47301208917 on `cb2ed7756`: Linux and lavapipe green, macOS and
  Windows were still running.
- **Not verified:** no row was clicked in the running editor; a job on a big world (one thread: about a tile decode and
  encode each, see the `shortcut:` in `LandscapeEdit.h`); the mix switch with the real mix material on screen; that a far
  image baked before a job is rebaked after it (the tiles' hashes change, not looked at); Windows replacing an open pack
  from this path (the pack source opens with FILE_SHARE_DELETE, as for Generate).
- **Left out on purpose** (table at the top): Reset Sculpting, the two resolution rows, a heightmap over an existing
  pack, a Clear Paint row. Sculpt rates against the old inline loops were never compared.
- **Next steps:** 1. step 10: `McpToolsTerrain.cpp` through a session region, `World.Water.*` in `EngineApi.cpp`
  (`landOf` wants a `TerrainComponent`), the Create flip. 2. step 11's table on mains. 3. step 16 on NN-WS03 (offline
  on 4.12.).

## Handoff (step 10 closed: MCP terrain tools, script water and the water queries on tiles, 4.12.)

- **State:** `claude/landscape-one-system` @ `24e1834df` (pushed). ctest 423/423, help audit green, Editor / Game / he_tests
  build (Release, macOS). Step 10 (Hive 1876) is done; open are step 11 (1877) and step 16 (1882, NN-WS03).
- **MCP terrain tools on tiles** (`McpToolsTerrain.cpp`, hook `McpTileGround` in `McpToolHooks.h` ~390, filled by
  `LandscapeWorldTools::mcpTileGround` (`LandscapeWorldTools.cpp` ~1195), wired at `EditorApplication.cpp` ~15118):
  `resolveTerrain` accepts a tile world, `focusTile` puts the edit session's region under the edit, the handlers run the
  same brush on a copy, `tileStep` hands the copy back as one undo step (snapshot, beginStroke, commit, endStroke).
  `terrain_lake` calls the lake entity layer inside such a step (`tileLake`). `terrain_heightmap` reads the region's
  tiles where the rectangle fits one, else the window's coarse heights (`coarseHeightAt`), and says which (`source`).
  Refused in words: play mode (`play_mode`), a running pack job, no open pack, an area wider than a region or off the
  world, a 'set' height outside the tile range. Coordinates are scene space (the floating origin is taken off).
- **Water queries** (`WaterQuery.cpp` `refresh`): the runtime's water region is one more landscape in the `WaterIndex`
  under the tile world's entity, so buoyancy, `World.Water.surfaceAt / depthAt / flowAt`, obstacle foam and the
  underwater camera see tile water.
- **Script API** (`EngineApi.cpp` water section, comment in `EngineApi.h` "TILE WORLD"): `bodyAt / levelAt / lakeSpline /
  wetCells` read the region (`waterOf`); every writing row is refused on a tile world with a log line (`landOf`, `tileLake`).
- **Play mode:** `LandscapeWorldTools::setPlaying` (set each frame at `EditorApplication.cpp` ~4389): a tile lake does not
  follow its spline and `TileGround::acquire` gives no region while the game plays; the MCP tools refuse edits, reads stay.
- **Decided:** scripts do not write a tile world's water. A write would land in the editor's edit overlay (in play mode
  too, where nothing restores it) and has no place in a shipped game (no overlay, no save). Suggested, not done: runtime
  edits of tiles as their own topic (edits beside the pack + savegame).
- **Verified (tests):** `test_landscape_world_ui` "mcp terrain tools on tiles" (through the app's own hook: info, heightmap,
  sculpt + undo / redo, no-op makes no step, refusals, paint, lake create / remove); `test_landscape_water` "a world with
  a sea" (index, script reads, a refused write); `test_mcp_tools_terrain` unchanged and green.
- **Not verified:** nothing was driven through a real MCP client against the running editor; no object was dropped into
  a tile lake in the running game; `terrain_mountain` on tiles has no test of its own (same path as sculpt); the
  underwater camera on tile water was not looked at; D3D / Vulkan untouched (no renderer change).
- **Known limits:** `reshape` / `dig` on a tile lake take their undo step before they know whether anything moves
  (`shortcut:` in `tileLake`); `terrain_lake`'s `body` (adopt a pond) is refused on tiles; the coarse heights exist only
  inside the render window around the editor camera (points outside come back null, `unloaded`); reads move the editing
  region; `Terrain::worldPos` is single precision (millimetres at 100 km).
- **Next steps:** 1. step 11: the table on mains (`he_perf_capture.py`, views 1 / 4 / 5, fresh cfgdir, back to back),
  then the owner's call on removing the old landscape path (keep the old-scene reader and its test). 2. step 16 on
  NN-WS03 when it is online. 3. PR `claude/landscape-one-system` -> `release/0.8.0` when CI is green (not merged by the worker).

## Step 11 measured again (4.12., Metal, M5, mains): acceptance still NOT met, the owner decides

Catania as it is today (a tile world with the owner's `StartupScene.hlp.edits` of 4.12.) against its old scene
(`StartupScene.before-tiles.hescene`), copies in the scratchpad, owner's render settings as `--set`, RVT and GI on, no baked
far image, `he_perf_capture.py --warmup 900 --frames 120`, old and tiles back to back, build `d2380b8df`.
`--detailed` twice per cell (both runs given where they differ), Shadow bucket as the control:

| view | G-buffer old | G-buffer tiles | Shadow old / tiles | timed passes old / tiles | RSS old / tiles |
|---|---|---|---|---|---|
| 1 (113 m up) | 2.19 / 2.18 ms | 3.06 ms | 0.17-0.21 / 0.30-0.33 | 4.8 / 5.6 ms | 1283 / 2672 MB |
| 4 (2100 m up) | 4.84 / 4.62 ms | 5.69 ms | 0.22 / 0.34 | 7.9-8.1 / 8.3 ms | 1318 / 2644 MB |
| 5 (300 m up) | 2.28 ms | 3.18 ms | 0.20 / 0.28 | 4.8 / 5.4 ms | 1281 / 2646 MB |

- The tile ground's G-buffer is 1.4 x the old one on views 1 and 5 and 1.2 x on view 4 (29.11.: 1.4 / 1.4 / 1.5 after the
  far reach; before that 1.9 to 2.9). Memory is about 1.35 GB more (29.11.: 800 MB more; not looked into).
- The `--no-counters` runs: 120 fps (the owner's `MaxFps`) and 0 hitches in every cell, so they say nothing here; the
  whole-frame GPU time read 22.9 ms on tiles view 4 against 9.4 old, a number this doc already calls no measure.
- Validity: every captured frame shows ground (mean level 142-184, never one colour); both logs build the GI probe grid.
  A first series was void: the project copies did not open (the team-server preflight waited for a sign-in, black
  frames, 2.9 ms everywhere). `HE_SKIP_PROJECT_PREFLIGHT=1` is needed for a copy of a team project.
- Not done: a far image baked for the copy; `mediaanalysisd` had gone quiet (load 1.2-2.0) for this series; one machine.
- **Nothing is removed.** The old landscape path stays until the owner says so; step 11 (Hive 1877) stays open.


## Where the tile world still loses time and memory (survey, 4.12., from the step 11 captures; nothing changed)

Figures are from the captures of build `d2380b8df` (Catania copy: 196 x 196 tiles of 512 m, 256 height cells, 128 weight
texels, 12 weight channels; read from the pack header). No new timings: the Mac was on battery. Tags: **M** measured,
**C** computed from code and header, **R** read in code only.

Frame time, tiles minus old (GPU, per pass):

1. **G-buffer +0.85 to +0.9 ms on every view (M).** The known levers, none applied: range factor 6 -> 4 gave about 0.6 ms
   on view 1 in the 29.11. series (a quality setting, the owner's call); the relief rule for the levels above the tiles
   (view 4, about 1.2 ms of vertices, 29.11. night handoff); thin 2 m triangles at grazing angles cost quad overdraw (R).
2. **Shadow +0.11 to +0.13 ms, GIShadow +0.09 ms (M).** The same patches drawn again per cascade; a coarser level for the
   shadow passes is the candidate (R, not tried).
3. **Open question, not a win:** Reflections -0.47 ms (view 4) and GIAccel -0.15 ms (view 1) are cheaper on tiles (M).
   Either the pass is cheaper, or the tile ground is missing from it. Check with a frame of each before trusting the gap in 1.
4. CPU is not the problem: p50 10.9 / 11.9 ms on tiles against 11.7 / 15.0 ms old (M); the old path pays
   `OcclusionCuller::refine` and `RvtLandscape`, the tiles do not.

Memory (RSS about 2672 against 1283 MB, device memory ends at 1780 against 1088 MB; M). Whether the device memory counts
into the RSS on this machine is not established, so the two deltas are not a CPU/GPU split.

5. **Atlas allocated for the whole budget up front (C).** `MetalLandscape.mm:203` makes the height array and three RGBA8
   weight arrays for `slotCapacity` = the store's 752 tiles: about 198 KB + 295 KB a slot, about 360 MB, on the first
   frame, whatever the camera sees. The device holds 640 MB more than the old landscape at frame 3 (M); about 280 MB of
   that is not attributed (second RVT page table 43 MB, far image, coarse world, the rest unknown).
6. **A tile's mips sit beside level 0 (C).** `LandscapeTileImageLayout` makes a layer 1.5 times level 0 where a chain
   needs 1.33: about 11 % of the atlas, about 40 MB. A real mip chain per array would also let the sampler filter.
7. **The store wants more than it holds (M).** "830 tiles wanted within 8000 m but the budget holds 752": the 350 MB
   budget, not the radius, decides. Either the radius comes down to what the budget holds (less memory, same picture
   where the far image takes over) or `cpuDataRadiusM` (3000 m) sheds the CPU copy of far tiles harder (R).
8. **Two RVT page tables (M)** of 2048 x 2048 x 12 mips on tiles against one on the old landscape, 43 MB each. Why the
   second one exists was not looked at.

Order suggested: 3 (it decides how large the gap is), then 5 and 7 (memory, no picture change), then 1's relief rule.

### Items 3 and 8 answered (4.12., read in code; no timing, the Mac was on battery and the captures' scratch folder is gone)

**3: the tile ground is in the ray passes, but only the 2 km around the camera.** `EncodeGIAccelBuild`
(`MetalRenderer.mm:9452`) adds ONE instance for the tile ground: the GI height clipmap, a region of 4 x 4 tiles = 2048 m
(`LandscapeGi.h`, `tilesPerSide = 4`), thinned to at most 513 x 513 vertices (4 m). The region moves when the camera leaves
its inner 2 x 2 tiles, so the ground ends 512 to 1536 m from the camera. Past that a reflection, GI shadow or bounce ray
finds no ground: the kernels have no coarse fallback (none found in `MetalRenderer.mm`). The old landscape puts every
chunk of the terrain into the structure (the caster loop is unculled). So the cheaper passes are not like for like:
- GIAccel -0.15 ms: one instance and one BLAS instead of all chunks. Real, and it stays.
- Reflections -0.47 ms on view 4: rays that would hit far ground end in the sky instead. The saving is a missing picture
  (far hills absent from water and wet-ground reflections, no far ground shadow in GI), not a cheaper pass. Closing it
  costs up to that 0.47 ms, so the like-for-like gap on view 4 is nearer 1.3 ms than 0.85.
- Not done: a second, coarse instance from the coarse world (the same mesh code, one more `GiHeightfield`; GL, Vulkan and
  D3D11 turn their heightfield path off at more than one entry, `RenderExtractor.cpp:961`, so that rule goes first).
  Not verified by a picture: a view over water with a ridge beyond 1.5 km would show it.

**8: the second page table is the far tier, by design.** `RvtLandscapeTiles.cpp:117` makes two consumers
(`TileRvtConsumer`, `TileRvtConsumerFar`: "the same graph, its own table and volume vectors"), each with a volume of
2048 pages a side (`:232`), each given to `SetRvtPageTable`. The far tier is on when the world is larger than the fine
volume and the backend reads it (`landscapeRvtFarTier`); `HE_RVT_FAR_TIER=0` switches it off. Not a leak. What it costs:
22 MB on the GPU (2048² x 4 bytes, 12 mips) plus the renderer's CPU copies of the table (`RvtTable::src`, `shadow`); the log
shows 43 MB more on the device per table, the part above 22 MB is not attributed. A far volume of 1024 pages a side would quarter that but halve its reach or double
its texel; not worth it against the 360 MB of the atlas (item 5).

### Where the ground is drawn each frame (4.12., read in code only; no timing, the Mac was on battery)

On a deferred Metal frame with TAA and GI the whole selected ground (65 x 65 vertices a patch, level by the MAIN camera's
distance in every pass, `LandscapeRuntime.cpp:669`) is rasterised once per shadow view (`MetalRenderer.mm:9021`), once in the
GI pre-pass (`:9966`, bucket GIShadow), once in the G-buffer (`EncodeLandscapeGBuffer`, three encodes: material, fine tier,
far tier) and once more in the velocity pass (`:16159`, `vertexVelocity`), which is committed inside the "GBuffer" bucket
(`:21053`). SSAO reads the G-buffer's depth and draws nothing.
- **Velocity (R, unmeasured):** the ground stands still, so its velocity is the camera's and follows from depth; the pass
  works every vertex again to write it. Candidates: velocity from depth where the target was not written, or as one more
  G-buffer target. The only A/B so far (TAA off, range factor 2, scale 0.25) is a setup this doc calls no measure.
- **Shadow views (R):** a cascade draws the main view's levels; a level picked for the cascade's own texel would be coarser.
  Needs the hilly test world: flat Catania cannot show the self-shadow it risks.
- **GI pre-pass (R):** position and normal of every pixel, made before the G-buffer exists; reading the G-buffer instead
  means reordering the passes (all geometry, not only the ground).
- Not levers, by this doc's own A/Bs: fewer height fetches a vertex (5.27 -> 5.19 ms), draw calls (CPU is lower on tiles).
- **Today's 3.06 ms has no vertex / pixel split** (the 1.28 / 3.87 split predates relief, early tests and the far reach).
  The run that gives it: `HE_LANDSCAPE_SCISSOR=7`, scale 1, mains, Shadow bucket as the control; then `HE_LANDSCAPE_PASSES`
  and TAA off for the velocity share.

## Handoff (the far ground in the ray structure, 4.12., Metal)

- **Goal of this step:** rays find the tile ground past the 2 km clipmap (item 3 above), without a colour step at the edge
  and without the whole far ground changing at once.
- **State:** done on Metal, hardware ray tracing. The other backends and Metal's software kernels are unchanged.
- **Correction to item 3:** a reflection ray is 200 m long (`m_giReflMaxDistance`), so "far hills missing from a water
  reflection" was wrong. What was missing: the ground under reflective pixels that are themselves past the clipmap (a high
  camera, view 4), and every GI sun shadow past it (those rays are 10 km long). The shadow is what the pictures show.
- **How it works:**
  - `LandscapeGi::updateFar` (`src/HE_Scene/src/LandscapeGi.cpp`, `landscapeGiFarHeightfield`): 512 x 512 cells of the
    window's coarse world around the camera, on the coarse grid's OWN points (32 m at the default tile, 16 km). Nothing is
    sampled between points, so a height does not change when the square moves; it moves in whole tiles and only when the
    camera leaves its inner half, or when the far data changed (`coarseRevision`). Made on the main thread.
  - `RenderWorld::tileLandscapeFar` (not an entry of `heightfields`: GL, Vulkan and D3D11 take one field), filled in
    `extractLandscapeGiHeightfield`. `HE_LANDSCAPE_GI_FAR=0` leaves it out.
  - `EncodeGIAccelBuild` (`MetalRenderer.mm`, `groundMesh` / `groundInstance`): a second instance with the clipmap's
    rectangle cut out (tile borders are grid lines, so the two never overlap), only together with the clipmap, with the
    same landscape entry and flat colour, so a hit is coloured by the same slope/height rule on both sides of the edge.
  - Every `intersection_params` culls back faces; every instance but the far ground opts out
    (`DisableTriangleCulling`). The drawn ground is finer than the 32 m sheet and lies under it in places: a ray that
    starts there leaves through the sheet instead of reading as shadowed.
- **Verified** (deployed Release editor, hidden, `docs/landscape-one-system-gi-far-2026-12-04/shot.sh`, a procedural
  40 x 40 tile world, two runs of one build are bit-identical):
  - `shadow-without.png` / `shadow-with.png`: at a low sun the ridges' shadows ended in a straight line at the clipmap's
    edge; now they run on into the valleys (`shadow-difference.png`).
  - No false shadow and no tint: the noon top-down pair with GI on is unchanged past the edge. Mean colour with minus
    without, over the pixels that differ by at most 12 levels: at most +0.65 of 255 (red), so no broad darkening.
  - The culling leaves other scenes alone: `HE_DUMP_GIREFLLANDSCAPE=1` (a single-sided TerrainComponent in two mirrors, GI
    on) from the editor before this change and from this one differ in 110 bytes of 3.7 MB; two runs of the old one in 70.
  - `topdown-wet-with.png`: wet ground seen from 2 km up with the clipmap's corner in the picture: no line at the edge;
    with and without differ in 1751 of 921 600 pixels, all puddles at the edge that now mirror ground.
  - `ctest -R "landscape|gi_|render_extract|test_gi"`: 43 of 43; the new case is in `tests/test_landscape_gi.cpp`.
- **Rules that keep coarse ground away from the camera:** the far instance is left out without a clipmap and while the
  camera stands outside the clipmap's rectangle (a jump: the far square follows at once, the clipmap's job later).
- **Not verified:** whether the witness ground took the Auto Landscape colour entry or the flat colour; any timing (the Mac was on battery): the mesh and BLAS of 524 000 triangles are built again when
  either square moves, on the render path, like the clipmap's. A mirror close to the camera cannot show the far ground
  (200 m rays), so the hit COLOUR past the edge was judged only through wet ground, not through a mirror. The normals of a
  32 m grid are smoother than the clipmap's 4 m ones: less rock in a hit's colour past the edge is possible, not seen.
- **Witness switches added:** `HE_DUMP_TILEWORLDGEN=<tiles>,<range m>[,<sea m>]` (writes a procedural pack for
  `HE_DUMP_TILEWORLD`), `HE_DUMP_GIREFLTESTAT=x,y,z,size` (moves the mirror witness). `HE_DUMP_STAMP` showed no cone in a
  dump here (not looked into).
- **Next steps:** 1. on mains: Reflections / GIShadow / GIAccel on views 1, 4, 5 with `HE_LANDSCAPE_GI_FAR=0` and without,
  and a flight for hitches at the squares' moves. 2. if the move shows: build the far mesh on a job. 3. the other backends
  (their heightfield path takes one field; NN-WS03 for D3D and Vulkan).

## Step 11: the removal (owner's decision 4.12. evening; worklist, kept current)

The owner decided to remove the old path although the acceptance is not met (G-buffer 1.2-1.4 x on Catania).
Cut list = the plan's line 52, not "every file named Terrain*":
- **Goes:** `TerrainSystem` (chunk meshes, tessellation, seams), `TerrainChunkComponent`, the single height-field body, the
  terrain entries of the GI landscape table, the RVT terrain driver, the chunk far material, `TerrainSync`, the old
  Landscape mode (`TerrainTools`' UI), MCP / script branches that act on a terrain entity.
- **Stays:** `TerrainComponent` as data (the tile brushes' region terrain, `LandscapeTileTerrain.h`), the brush and water
  functions on it, the scene reader and its test, `plan/applySceneLandscapeMigration`.
- Shared files (`RvtLandscape*`, the GI table, `RenderExtractor`, the renderers) are cut by hand, never by script.

Order (each stage builds, landscape tests green; pushed to the side ref `claude/landscape-one-system-removal`, merged
into the topic branch at a green CI only: a bee on NN-WS03 builds the topic branch for step 16):
1. [x] Old scenes still open: the convert job runs on scene open; the game logs an unconverted scene once, the export warns.
2. [x] Editor: old Landscape mode, `TerrainSync`, MCP and script branches.
3. [x] Runtime: `TerrainSystem`, `TerrainChunkComponent` (`ab4f584bc`), the height-field body (step 21).
4. [x] Renderers: the extractor's terrain entries, the RVT segments, the chunk far material, the backends' leftovers (step 21).
5. [ ] Witnesses and tests: SUBJECT and FLOOR both deleted; the FLOOR ones wait for a tile ground port, step 22.
6. [ ] Full ctest, help audit, Metal pictures (Catania, a converted old-form scene), Windows hardware check on NN-WS03.
   The Windows half is done (8.12., last handoff below).
7. [x] Handoff with every lost capability named (below).

### Step 11 survey (4.12., two read-only passes; kept so nobody classifies this twice)

Dependencies that decide the cut:
- **Nothing converted a scene on open** (only `HE_CONVERT_LANDSCAPE=1` or the Setup button). Stage 1 makes `pumpConvert`
  (`LandscapeWorldTools.cpp`) start `startConvertScene` once per opened scene. The game ran the old path
  (`SceneSystems::tickWorld` -> `TerrainSystem`, `GameApplication.cpp:3547-3569`); the export wrote the `TerrainComponent`
  as it was (`ExportDialogPanel.cpp` `bakeFarLandscapes` :1613, `bakeRvtBase` :1648 are old-only, `shipLandscapePack` :1564 tile).
- **The migration needs** `computeTerrainHeightField` (`TerrainMeshGenerator.cpp:72`, with `terrainFbm`; `terrainHeightAt`
  is used by ten data-only tests too): those move to a data file before `TerrainMeshGenerator` goes. `TerrainChunkComponent`
  only for deleting chunk children (`LandscapePackBuild.cpp:708`); `isTerrainGenerated` also covers water surfaces and proxies.
- **Water is driven from `TerrainSystem::updateTerrains`** (`WaterLake::syncSplines`, the surface pass, `WaterSurface.h:16,32`):
  it needs its own driver before the system goes.
- **The Landscape mode's file stays**: `TerrainTools::renderPanel` draws the tile tabs (`drawModeTab`) and the Create form;
  `drawWaterBodies`, `foliageLayerRows`, `applyGroupMeshesRow`, `foliageSetRows` are shared with the tile mode. Old-only in it:
  `sculptInViewport`, the tabs of a `TerrainComponent` entity (from ~2204), `drawHeightmapBlock` and the two imports.
- **Old-only, no tile path:** `LandscapeHlodBaker.cpp`, `bakeWorldLandscapes` (`LandscapeHlod.cpp:227`), `RvtBaseBake.cpp`,
  `rvt::paintPages(HlodBaker&)`, `LandscapeFarBake.cpp:37-206`, in `RvtLandscape.cpp` the segments (`syncScratch`,
  `refreshAnalysis`, `stateHash`, `attach`, `refreshFallback`, `applySwap`, `deactivate`, `remove`, `updateNearChunks`);
  its pool, settings and `tick` are shared with `RvtLandscapeTiles.cpp`. The tile bake does not use the chunk path.
- **Tile equivalents:** collision yes (`LandscapePhysics`); navmesh partly (`LandscapeNavigation`: ground only, in the
  editor only in Play; a baked single navmesh loses its ground); **tessellation near the camera: none**; **two-person
  editing (`TerrainSync`, `publishTerrainPatch`): none**; foliage shares the scatter code.

Dump witnesses in `EditorApplication.cpp` (lines of 4.12.): terrain as SUBJECT, deleted: LANDSCAPELAYERS 7849, TERRAINTICK
9984, LAYERREPAINT 10372 + 13985, RVTBASE 12984, RVTDRIVER 13124, RVTTILES 13557, HLODFAR 13864, the default dump's
`dumpRvtTick` 13959, `EngineCheck.cpp` ~1590 (the old comparison row). As FLOOR, need another ground: WATERDROP 7027,
GIREFLLANDSCAPE 7420, GIHFTEST 7945, TEXARRAY 8003, TEXBOMB 8135, FOLIAGETEST 8267, AUTOLAND 8487, WATERLAKE 8849,
WATERBRUSH 9334, LAKEEDIT 9579, MOUNTAINTEST 9920, TRAILTEST 11753, TRAILDRAG 11771 (both tied to tessellation), GIREFIT
13993. Live: `SceneSystems.cpp:123/166/171`, the MCP `terrain.regenerate` hook 15140, `StampHeightmapPanel.cpp:181/569`.

Tests: old-only (deleted): `test_terrain_sync`, `test_terrain_tessellation`, `test_terrain_tools_ui`,
`test_mcp_tools_terrain` (its tile case moves), `test_rvt_journal`, `test_rvt_base_bake`. Mixed (the old cases go or are
ported; about 68 of 498): `test_terrain` (~23), `test_water_surface` (~23, `Rig::update` = `updateTerrains`),
`test_water_stream` (5), `test_foliage` (4), `test_foliage_rules`, `test_terrain_excavate` (2), `test_water_brush`,
`test_water_lake` (2), `test_water_obstacle`, `test_water_perf` (2), `test_hlod_assets`, `test_viewport_pick`,
`test_viewport_actions`, `test_scene_serializer`. 24 data-only files and the 8 tile files stay.
CMake: `TerrainSystem.cpp`, `TerrainMeshGenerator.cpp` in `src/HE_Scene/CMakeLists.txt:59-60`; `McpToolsTerrain.cpp`,
`TerrainTools.cpp`, `TerrainSync.cpp` in `src/HE_Editor/CMakeLists.txt` (162, 311, 392) and `tests/CMakeLists.txt` (738, 850, 1052, 1192).

## Handoff (step 11: the old path is removed, 4.12. night)

- **Topic / step:** 355, step 11 (1877) stays OPEN: the Windows hardware check and one picture are missing (below).
  Step 16 (1882) is blocked: Claude's login on NN-WS03 has expired (runs 3236, 3237 failed at start).
- **Commits:** `968cfe7bf`..`9feed6b18` (convert on open, the old mode, `TerrainSync`, MCP) and `ab4f584bc` (the runtime).
- **Done:**
  - Convert on open: `LandscapeWorldTools::pumpConvert`, called every editor frame (`EditorApplication.cpp`, search
    `pumpConvert`). An unconverted world logs once (`SceneSystems.cpp:117`), the export warns (`ExportDialogPanel.cpp`,
    `shipLandscapePack`).
  - Deleted: `TerrainSystem`, `TerrainChunkComponent`, `LandscapeHlod*` (chunk far material; the cell proxies'
    `LandscapeHlodProxies` / `LandscapeCellHlod` stay), `LandscapeHlodPlan`, `RvtBaseBake`, `RvtProducer`, the segments of
    `RvtLandscape.cpp` (1112 -> 317 lines), `WaterSurface.{h,cpp}` + `WaterSurfaceComponent` (nothing drove them any
    more), the old half of `LandscapeFarBake`, the export's RVT base rows and chunk far bake, `ProjectRvtSettings::
    activationRadiusM` / `nativeNear` with their rows, the old row of `landscape_gpu_check`, the terrain branch of
    `ViewportPick`. `Components/LandscapeGenerated.h` holds `isTerrainGenerated` (proxies only).
  - `EditorApplication.cpp` 19434 -> 15018 lines: every dump witness built on a `TerrainComponent` landscape.
  - The navmesh skips the tile water sheet (`NavigationSystem.cpp`, was `WaterSurfaceComponent` only).
- **Verified (Mac, Release, Metal):** HorizonEditor, HorizonGame, he_tests, asset_compiler, hpak_packer,
  landscape_gpu_check build; ctest 417 of 417; `editor_help_audit.py --check` (2377 entries); `landscape_gpu_check
  --only metal` and `--only gl` exit 0 (ground casts 150 vs 223, GI 113 vs 218, as before). Convert on open in the
  hidden editor: a copy of Catania's `StartupScene.before-tiles.hescene` as a project's startup scene became 196 x 196
  tiles in 16.9 s, the scene was saved without a `TerrainComponent`, and the reopened project draws its ground
  (`HE_CAPTURE_FRAME`). `HE_DUMP_TILEWORLD` (8 x 8 generated tiles): ground from pages, "active after 45 ticks"; the
  picture is the same as from an editor built at `fa654129d` (0.16 % of the bytes differ).
- **Found, not from this step:** with texture group 1 (Desert) the tile ground has black flecks on Metal, before and
  after the cut alike, with the virtual texture on or off; gone with `HE_LANDSCAPE_PASSES=0`, groups 0 and 2 are clean,
  an editor of release (`442a5810d`) is clean. `HE_DUMP_TILEWORLDGEN=8,300,20 HE_DUMP_TILEWORLD=<pack>,1`, camera
  (2000, 400, 2000), pitch -25.
- **Not verified:** Windows and Linux (the Windows job of the last CI run never started; CI on the PR compiles them);
  Metal pictures of the owner's Catania after the cut; the kept test cases whose bodies changed were never seen red.
- **Lost with the old path (regressions, named):**
  - Tessellation / displacement near the camera, trails that plough it; two-person landscape editing (`TerrainSync`).
  - Water on a tile world is the plain sheet: no Flow / Stream / Tessellation material variant per body, no spray at a
    fall, no underside for a camera in the body (`waterCameraKnob`), no sheet rebuild on `noteGroundChanged` (no caller).
  - Foliage re-scatter after a sculpt, resize or repaint was the rebuild gate's job; the tile path scatters per tile
    (`LandscapeFoliage`), whether it follows a stroke has no test here.
  - Export: "Bake RVT base" and the chunk far material; the tile far image stays. MCP: `terrain_lake`'s `body`.
  - A scene with two terrains, or a rotated / scaled one, is not converted and has no ground.
  - Navmesh: ground per tile only, in the editor only in Play. Details rows of the terrain entity.
- **Deleted tests that guarded behaviour a landscape still needs** (tile equivalents to check or write, step 22):
  weightmap layers 4..11 reaching the GPU, the collider following an edit without `addEntity`, 0..1 UVs under a layer
  blend material, foliage re-scatter (4 cases), water sheet rebuild after a sculpt, the id collision of the water material.
- **Witnesses that need a tile ground port (step 22):** AUTOLAND (+MESHES, MIRROR, ARRIVE), TRAILTEST / TRAILDRAG,
  RAWTEST, GIHFTEST, TEXARRAY, TEXBOMB, FOLIAGETEST, GIREFLLANDSCAPE, GIREFIT, MOUNTAINTEST, WATERDROP, the look half of
  WATERLAKE. Gone for good (subject): LANDSCAPELAYERS, LAYEREDIT / LAYERREPAINT, TERRAINTICK, HLOD*, RVTTEST, RVTBASE,
  RVTDRIVER, RVTTILES, AUTOLANDSAVE, WATERBRUSH, LAKEEDIT. Originals: `git show fa654129d:src/HE_Editor/EditorApplication.cpp`.
- **Out of CI until step 22:** `scripts/he_vk_imagetests.py` lost the cases `landscape`, `layer_meshes`, `gi_stripes`,
  `underwater` (they drove the deleted witnesses; lavapipe went red on them) and `ci.yml` the Windows layer-mesh step.
  About 35 manual scripts under `scripts/` still call deleted witnesses (`git grep -ln "LANDSCAPELAYERS\|AUTOLAND\|WATERLAKE" -- scripts`).
- **Left in the code (step 21, none of it runs for a tile world):** the implicit height-field body of a
  `TerrainComponent` entity and `ColliderShape::HeightField` (`PhysicsWorld.cpp:1278`, `1459`, `~1960`: an unconverted
  scene still COLLIDES with ground nobody draws); `RenderObject::terrainChunk` / `terrainEntity` and their branches in
  the five backends, `IRenderer::SetRvtLandscape` / `SetRvtNearChunks` / `SetRvtNearMaterial`, `RvtNearChunks.h`;
  `Hpak::PackSettings::ExtraAsset` (no producer); HE_Net's TerrainPatch message; `FoliageSystem::update`'s entity
  branch; `TerrainComponent`'s runtime fields (`uvTilingBuilt`, `avgLayerWeights`, `rvtJournal`); in the editor the
  green preview of a new single landscape (`EditorApplication.cpp` ~4984), the first-run camera on a terrain (~13270),
  `TerrainSync::serializeWithoutGrids` in collaboration (~11186); about 50 comments that still name `TerrainSystem` or
  `WaterSurface` (`git grep -n "TerrainSystem\|WaterSurface" -- src`).
- **Next steps:** 1. Log in on NN-WS03, then the hardware check of step 11 and step 16 there. 2. The Desert flecks
  (above). 3. Step 21, then step 22.

## Handoff (step 11, Windows part, release merged, 8.12., NN-WS03)

- **Topic / step:** 355, step 11 (1877), the Windows half only. The Mac half is renderer-perf's.
- **Commits:** `b7521ae34` = `release/0.8.0` (`b40ae79e9`) merged into `020063950`, plus this note.
- **Conflicts:** `M_AutoLandscape_Desert.hasset` regenerated (`landscape_tex_gen EditorDeps/EngineContent/Materials
  --material --group Desert`): 146758 bytes here and on the Mac; with release's file `test_landscape_groups.cpp:383`
  fails (seen). `EditorApplication.cpp` includes: release's `UIEffectMaterials.h` is in, `GiLandscape.h` stays deleted
  (its only user, the AUTOLANDMIRROR dump, left with the old path).
- **Verified (MSVC Release, RTX 4070, tree `F:/hw355b`):**
  - all targets build; the C++ warnings of the files recompiled (an incremental tree) are in doctest, `TrailSystem.cpp`,
    `RendererFactory.cpp` and test files, none in a line of the removal or the merge
  - ctest 419 of 419 (inside vcvars, scratch APPDATA); `editor_help_audit.py --check` exit 0
  - `landscape_gpu_check --only d3d11|d3d12|vulkan|gl` exit 0. D3D11 / D3D12 print the same result lines as on 4.12.;
    Vulkan / GL differ by tens of pixels, as two runs of 4.12. do among themselves
  - convert on open, the old 40 km witness scene, on all four backends: 6241 tiles in 1.4-1.7 s, the scene saved with a
    tile landscape and no terrain
  - reopening that project on all four: no second conversion, no load error, the ground drawn with its material
- **Not verified:** Catania against the baseline: NN-WS03 has no HorizonEngine project of that name (the `CataniaGame`
  folders on F: are Unreal projects), and no frame times or pictures were compared with a build from before the cut
  (`release/0.8.0` would be one). Also not: the game or an export, collision on the converted world, the AMD iGPU,
  Vulkan validation, Linux (CI).
- **Not seen:** post 3184 arrives cut off after about 500 characters for every reader. Item 1 (the merge) is known,
  with renderer-perf's correction of it; whatever items 2 and later asked for was not done.
- **Seen, not touched:** a noisy band in the far ground of Vulkan's `landscape_gpu_check` picture
  (`engine_material_deferred`), there on 4.12. before and after step 16 as well; the hint in
  `test_landscape_groups.cpp:383` says `--group 1`, the tool takes the name; `landscape_*.png` from an earlier run lie
  untracked in the root of the `C:/hw355` worktree.
- **Traps:** with a scratch APPDATA the editor has no engine content cache: the landscape arrays are gitignored and the
  ground is white with `Cannot load asset` errors. For pictures keep the real APPDATA and redirect `HE_CONFIG_DIR`;
  such a GL run also warms the real program cache (`glprogcache`), so the next GL capture builds by the cached path.
- **Next steps:** 1. Items 2+ of post 3184 and the Mac half (renderer-perf); the queen decides when 1877 closes.
  2. Step 21, step 22.

## Handoff (step 21, the old landscape's leftovers, 8.12., NN-WS03)

- **Commits:** `3dc3247a3` (renderers), `ff85b755f` (physics), `a1a0bbdbf` (dead data), `a0df1f88e` (comments), and the commit
  after this note's first version (underwater id, test comments; full build and ctest rerun after it).
- **Done:** the whole "Left in the code" list above. Collider shape 5 is `ColliderShape::RetiredHeightField`: it loads
  and saves, physics builds the authored box (`PhysicsWorld.cpp`, the unknown-shape branch). `FoliageSystem` is only
  `scatterLayer` now; the foliage tests scatter through `tests/FoliageEntityScatter.h`. `TerrainSync` is deleted;
  `SceneSerializer::replaceEntityComponents` keeps `FoliageComponent::activeLayer` in its place.
- **Decided:** the green grid preview stays (the list was wrong: the tile world's Create form uses it). No collaboration
  protocol bump (nothing sent terrain patches since step 11); message ids +39/+40 are not reused. Names that stay
  because they are live: the script struct `WaterSurface`, the node `WaterSurfaceData`, the by-name purge of old
  generated entities (`HorizonWorld.cpp:307`). `UnderwaterCameraData::terrainEntity / bodyId` went too: their reader
  (`waterCameraKnob`) left in step 11, so the water's "underside only for a camera in this body" knob is not set either.
- **Behaviour that changes:** an unconverted scene no longer collides or grows foliage on its invisible ground; a project
  without a saved view no longer frames a terrain on first open; in a session, a selected unconverted terrain now sends
  its grids inside the component blob.
- **Verified (MSVC Release, RTX 4070, `F:/hw355b`):** all targets build; ctest 418/418 (one file fewer than step 11);
  help audit exit 0; the step's `git grep` is empty; `landscape_gpu_check` exit 0 on D3D11/D3D12/Vulkan/GL; the editor's
  `HE_DUMP_GIREFLTEST` frame with GI reflections is equal to the 4.12. build (`F:/hw355w/editor-after`) on those four
  (max difference 1 of 255).
- **Not verified:** Metal (not compilable here) and Linux: CI. No live collaboration session.
- **Left, found on the way (nothing runs it, not on the list):** the GI reflection's page lookup (`giRvtAlbedo`,
  `rvtA/rvtB` always zero: `MetalRenderer.mm`, `gi_refl*.comp/.hlsl`, `D3D_Shared/HlslSources.h`);
  `RenderObject::landscapeIndex / weightmapTextureId / landscapeLayerWeights` and `LODComponent::refinedMeshId /
  stitchedMeshId` are never written; the foliage `dirty` flags lost their engine reader IN THIS STEP and stay on purpose
  (the brushes' change record, asserted by tests, and what `tests/FoliageEntityScatter.h` picks layers by);
  `water::noteGroundChanged`,
  `Field::materialWait`, the Flow / Stream / Tessellation water ids and the fall-spray assets have no user (the lost
  capability is named above); `matRvtEditReaches` is used by tests only.
- **Seen, older than this step:** on D3D11 that `GIREFLTEST` frame lacks the mirror floor and two cubes the other three
  backends draw (the 4.12. build and a topic 342 build give the same D3D11 picture).
- **Next steps:** step 22 (witness ports); a decision on the water capabilities and on the "Left" list.

## Handoff (step 22, tile ground witnesses and guards, 8.12., NN-WS03)

- **Commits:** `c1424f899`, `67e1c6c22`, `105b8397f`, `e7e22bc4b`, then the merge of origin (release/0.8.0's UI backdrop).
- **Witnesses:** all of step 11's port list run on tiles, in `src/HE_Editor/DumpGroundWitnesses.cpp`, same switches and
  views. Each authors a `TerrainComponent` as before and the editor's scene conversion makes tiles; the camera moves with
  the scene, so positions in the log are the moved ones. A witness that places something afterwards adds
  `m_dumpGroundShift`. TEXARRAY / TEXBOMB stand on 128 m at y 274.24, FOLIAGETEST on 512 m (was 400).
- **Weaker than before:** GIREFIT has two small crates on opposite ground corners so a probe grid exists off Metal; the
  old second landscape is a slab. Its "validation stays quiet" half is NOT met on Vulkan (TLAS error, below); D3D12 with
  the debug layer was quiet. RAWTEST's raw sRGB green reads 170 where its log line says 169.
- **Struck knobs:** TRAILTESS and TRAILDRAG's refine / LOD / seam numbers (no tessellated trails on tiles); WATERTESS,
  spray and fall logs, per-sheet logs (one water material, no spray); SAVESCENE / AUTOLANDSAVE (scene files for perf
  runs); FOLIAGETEST's scatter time (jobs).
- **Guards:** `tests/test_landscape_edit.cpp`, cases "tile ground guards: ...": layers 4..11 in the atlas uploads, the
  collider follows sculpt and undo, foliage re-scatters after sculpt and repaint, the water sheet follows a sculpt.
- **Bugs fixed on the way:** collider and foliage did not follow an edit; the atlas asked for more than 2048 array layers,
  so 128 / 256 m tile worlds drew nothing (D3D12, Vulkan); a converted terrain's height offset was outside the pack's
  range; the conversion dropped `stream`, `streamDepth`, the outline and more, so a stream became a flat sheet for good.
- **CI:** `he_vk_imagetests.py` cases `layer_meshes` and `underwater` and the Windows layer-mesh step are back.
  `landscape` and `gi_stripes` are not: they stood on LANDSCAPELAYERS.
- **Verified (MSVC Release, RTX 4070, `F:/hw355b`):** ctest 418/418 before and after the merge of origin; help audit; every
  witness run hidden on D3D12 and its frame looked at; TRAILTEST against a control; ARRIVE early = mid, 0 pixels apart;
  GIREFIT logs two grids on D3D12 and Vulkan; `layer_meshes` on D3D11 / D3D12 / Vulkan, `underwater` on Vulkan.
- **Not verified:** Metal, GL, Linux / lavapipe (CI), also not that the new file compiles with GCC or Clang. The Linux
  job "Vulkan image tests (offscreen)" gates and now runs the two restored cases: a red there may only mean they were
  never run on lavapipe against the tile ground. The Mountains texture arrays are not in this machine's cache: the
  frames used placeholders from `landscape_tex_gen`, so material looks are not judged. No picture was compared with one
  from before step 11. AUTOLANDMIX / GROUP / SIZE were not run. No timings. The ~35 scripts under `scripts/` that call
  these witnesses were not run.
- **Found, not fixed:**
  - GI off Metal: only Metal reads `RenderWorld::tileLandscapeBounds`, so the probe grid fits mesh objects only (a tile
    world without meshes gets none). The mirror witnesses show sky where the ground should be (seen D3D12, Vulkan).
  - Vulkan: the TLAS is kept when its buffer is large enough although the structure was created smaller
    (`VulkanRenderer.cpp` ~16396): a validation error when an instance is added (GIREFIT shows it).
  - Floating origin: materials read absolute positions, the trail field holds scene positions and `FloatingOrigin` does
    not shift it. With an origin of (64, 0, 64) no footprint showed (code read, one observation). Water ripples likely
    the same (code only).
  - A converted flat terrain gets a 1 m height range and edits clamp to it (`LandscapeEdit.cpp:428`; code only).
  - From the code only: the tile navmesh does not rebuild after an edit (GI clipmap likely too), and a sleeping body on a
    replaced ground field is not woken.
  - Step 11's two other deleted guards (0..1 UVs under a layer blend, the water material's id) were not in this step.
- **Waiting for the owner (Hive request 202, open, nothing built):** per-body Flow / Stream / Tessellated materials,
  spray at a fall, the underside only for a camera in the body.
- **Next steps:** 1. the water answer. 2. the tile ground in the probe grid and the ray structure off Metal. 3. the Vulkan
  TLAS size. 4. read CI on this branch.
