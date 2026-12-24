# Far water on tile landscapes (23./24.12.2026)

**Step 1 is built** (option A, sections 7 and 8). Sections 1 to 6 are the design as the owner approved it on 23.12. ("Ja, so bauen", through
the Catania session): option A, the map read at every start, distant rivers left to step 2. On 24.12. the owner added "Store map in pack too".
Base `origin/release/0.9.0` @ 3837780c3.

## 1. The problem

* Water is built for a region of 4 x 4 tiles (2 x 2 km) around the camera (`LandscapeWater.h`). The region's edge can be 512 m away.
  Beyond it there is only the sea bed.
* A body with `stream = true` stays invisible. **The cause is build time, not a missing feature:** `water::buildSurface` reads the flag and
  does lay the sheet along the ground on tiles (`WaterMesh.cpp:1167`), but the time grows about tenfold with every doubling of the length.
  Measured, 20 m wide, on a 5 % slope, with the calls `LandscapeWater` makes:

  | Length | 32 m | 64 m | 128 m | 256 m | four of 2 km |
  |---|---|---|---|---|---|
  | Build | 5 ms | 24 ms | 0.2 s | 2.1 s | not done after 60 s |

  At that rate a river through the region takes many minutes, and until it is done **the region's other water is missing too** (one job
  builds them all). Besides, the proxies always use the still-water material, so a finished stream would show no current.

| Caldor (sea starts about 2 km out: none of it is water) | Westbruecke (blue = water, pale = painted sea bed past the region) |
|---|---|
| ![](landscape-far-water-2026-12-23/before-caldor_kueste.jpg) | ![](landscape-far-water-2026-12-23/before-westbruecke.jpg) |

(D3D12, editor, GI on, same engine commit; from the Catania project. They are taken again per backend once the first step is built.)

## 2. What the test world needs (measured, CPU only)

`Catania.hlp`, 196 x 196 tiles, 1.41 GB, read-only, throwaway tool on the EngineSDK. The file was probably in the OS cache.

| Question | Answer |
|---|---|
| Tiles with water | 11 870 of 38 416; 9 727 of them hold one body and nothing else |
| Which body owns each 32 m cell: reading every tile once | 3.3 s with 6 threads, 6.1 s with 4, decoding all of level 0. 0.06 ms read + 0.42 ms decode a tile |
| The whole world's water as quads, merged inside each tile | 44 414 quads at 32 m, 25 787 at 64 m, 16 894 at 128 m; about 20 ms for the world |
| The same in blocks of 16 x 16 tiles (8 km) | 109 blocks with water, the largest 979 quads |
| Bodies besides the sea | 238 seen. 33 have no fully wet 32 m cell, 168 have 1 to 3, 36 have 4 to 15, **one has 16 or more** |

So the geometry is small even at 32 m. The costs are the read at start and the water shader's pixels.

## 3. Options

| | A. Far sheets as meshes (**recommended**) | B. Water in the ground shader | C. One plane per body |
|---|---|---|---|
| Idea | A coarse map of who owns which 32 m cell becomes flat sheets with the engine's water material; the ground hides them at the coast | The far ground's pixels below a body's level are shaded as water | A large quad at the level, the ground hides it |
| Join at 2 km | Same material, same level, pattern from the world position: nothing changes at the border except the mesh | Another shader, opaque, no mirror: the border shows | Same as A |
| Correct for | Every flat body | Every flat body | A sea only. A lake's plane hangs over the valley below its dam, and dry land below sea level floods |
| New code | Scene code only, plus one flag in the extractor (section 5) | A water shader and a level texture in **five** backends | Least |
| Near water changes | No | No | Yes, needs the same hole as A |

### Cost per backend

| | A | B | C |
|---|---|---|---|
| D3D12, Vulkan, D3D11, OpenGL | No shader or pipeline work. At most 109 more draws, about 90 000 triangles in total, fewer after frustum culling. **GPU time not measured** | Port and accept each | As A, 1 draw per body |
| Metal | The same path; cannot be run on this machine | Hand-written MSL as well | As A |
| Memory | About 5 MB of meshes and at most 6 MB for the map in this world | 20 MB of texture | Nothing |

The known GPU number: the water shader costs in proportion to the pixels it covers, +9 ms at 4.3 MP when a lake fills the view 3 m up, on an
M5 (`perf-water-cost-2026-10-21.md`). From the coast the far sea is a narrow strip. From a mountain or in flight it can be a third of the
picture; that is the view to measure.

## 4. Option A in detail

1. **Map.** One background job after the landscape starts reads the tiles' water. Per tile: dry, one body, or 16 x 16 ids. Only the water
   streams are decoded, and only for tiles whose header says they have water. The far water appears once, when the job is done.
2. **Cells.** A 32 m cell is wet when any 4 m cell in it is; the body with the most wet cells owns it. The sheet therefore reaches at most
   32 m under the bank, and the ground cuts the visible coast, as it does for the near sheets.
3. **Which bodies.** Flat bodies with at least 16 fully wet cells (1.6 ha). In Catania that is the sea and one other. The river reaches stay
   near-only: the far ground (32 m samples and coarser) does not resolve their beds, so they would show as fragments. Streams: step 2.
4. **Meshes.** Blocks of 16 x 16 tiles, one proxy entity each, all bodies of a block in one mesh. Squares of mixed size meet at shared
   vertices, across blocks too, so no pinholes inside the far water.
5. **The hole.** The far sheets leave out exactly the tiles of the region that is drawn now. When a new region arrives,
   `LandscapeWorldProxies::sync()` swaps near sheets and the at most four blocks it touches in the same call: never a gap, never water twice.
   No region yet: no hole. A world of 2 km or less gets no far water and does not change.
6. **Edits.** Changed tiles are read again into the map, a changed water table makes the blocks again.
7. **Switch.** `HE_FAR_WATER=0` turns it off, for the before/after comparison.

Tests: near area + far area = the body's area with no overlap; every inner edge has exactly two triangles; hole and region change in one
`sync()`; an edited tile shows up; streams and small bodies stay out; a small world has no far sheets.

## 5. Risks, to be settled by picture before it counts as done

| Risk | Why | Answer |
|---|---|---|
| **Sea bed flickers through the sea from high up** | Depth is D32F with near = 0.1 m and not reversed. One step is about 60 to 120 m along the ray at 20 km. Harmless 50 m above the sea; from 1 000 m up at that distance it needs roughly 6 m of water or more, and more further out | High view (1 000 to 3 000 m) is part of the acceptance. If it flickers: lower the far ground under fully wet cells (scene code), or a small depth bias on the water's pipeline (each backend) |
| **Swell turns to noise in the distance** | In `waterMaterial()` waves B, C and the chop fade with distance, **the 14 m swell (A) never does**. It has never been drawn past about 2 km | Fade it by distance in `mat_gen`, for near and far alike, so no border appears. Changes `Water.hasset` |
| **Sheets 100 km wide stretch the sun shadow and the GI probe grid** | Both fit a box around all objects (`RenderExtractor.cpp`, `GIProbeGrid.h`). Water has to stay in the GI pre-pass, or its reflections start from the sea bed | A flag that keeps far sheets out of the two boxes only |
| Pinholes on the 2 km border | Long near edges meet short far ones | On one plane at most a stray pixel; look at it in motion |

**Limits that stay:** rivers end at the region's edge until step 2. The sea ends at the world's edge. Buoyancy, the underwater camera and
`waterSurfaceAt` keep answering inside the region only.

## 6. Decisions for the owner

1. **Option A?** Recommended.
2. **Where the map comes from.**
   * (a) **Read at every start** (recommended for this step). Works with every pack there is, and after edits. Price: the pack's wet tiles are
     read once in the background, a few seconds on an SSD, during which the sea is missing.
   * (b) Also store it in the pack at export, as an optional tail section like the far image. The exported game then has the sea in its first
     frame. More code and a format addition; (a) is still needed for the editor. It can follow without redoing anything.
3. **Rivers in the distance** stay out until step 2. Agreed?

**Step 2 (streams on tiles), outline only:** find what makes `buildSurface` grow like that for a stream and fix it, then give stream sheets
the material's Flow + Stream switches in `LandscapeWorldProxies`. Then far streams, if wanted. Not yet confirmed in the game's own world: the
Catania pack holds no stream body today. Its author saw a dry bed at 70290, 36480 with one `stream` body and replaced it with flat reaches; to
rebuild the case, go back to a stream body in a copy of `F:\Catania\Tools\kartenbau\main.cpp`.

## 7. What was built (24.12.2026)

| Where | What |
|---|---|
| `LandscapeFarWater.{h,cpp}` (HE_Scene) | the map (`readTile`, a job per row of tiles), `blockMesh`, edits, `bakeMap` / `readMap` |
| `LandscapeRuntime` | `farWater()`, updated after the water region; `HE_FAR_WATER=0` switches it off |
| `LandscapeWorldProxies::sync` | one entity per block (`Kind::FarWater`); the hole changes in the call that swaps the region's sheets |
| `LandscapeTileSource::loadWater`, `kLandscapeWaterOnly` | a tile's water without its heights and weights |
| `RenderObject::backdrop` | keeps the blocks out of the sun shadow's box and the GI probe grid's |
| `HorizonRendering/WaterClip.h` (`drawClip`) | the water's depth offset, used by the scene pass of all five backends |
| `landscapePackSetTails`, `finishExportedPack` | the map as an optional tail section 'HLFW' of the SHIPPED copy; without it, or if it does not fit, the tiles are read |

**The bed did flicker through** from 1 000 m and 3 000 m, far worse than section 5 guessed. A sheet and its bed are drawn with different matrices,
and the rounding of each is metres of depth. In float arithmetic a sea needs 15 m (1 000 m up) to 47 m (3 000 m up) of depth at 20 km before
its surface wins, even in the game with its floating origin. `drawClip` moves the engine's water, near and far alike, nearer by that error: five
steps of the depth buffer plus 8e-8 of the camera's distance from the origin. Price: from a mountain, low land right at the water is covered by as
much as was undecided before, at most one 32 m cell inland, and the shore shows slight 32 m steps close below a high camera. What stands IN the
water is covered a little too: at Westbruecke, 58 m up and 40 km from the origin, the piers look about 0.9 m shorter in the editor. The amount goes with
the camera's height above the water and its distance from the origin, so in the game, with its floating origin, it is some 5 cm there.
The GI pre-pass keeps the plain matrix: with the offset in it (tried on D3D12) the reflections did not change.

**Order of blending.** A block is sorted by its middle, which can be beside the camera, so smoke in front of the sea could be painted over. Draws
marked `backdrop` are blended first (`RenderSorter::drawSortPriority`).

**Faint grain far off** (0.5 of 255 levels from frame to frame with TAA, camera still). Its strength differs as much between two runs with the same
settings as with and without reflections, so its cause is not proven; the swell that never fades is the likely one. `Water.hasset` was left alone.

### Pictures (NN-WS03, RTX 4070, editor, GI on)

D3D12, without and with far water (the pale ground in the left column is a far image baked without the material, set aside for the right one):
![](landscape-far-water-2026-12-23/d3d12-before-after.jpg)

D3D12 from 1 000 m and 3 000 m, without and with the depth offset:
![](landscape-far-water-2026-12-23/d3d12-high-without-and-with-depth-offset.jpg)

Vulkan:
![](landscape-far-water-2026-12-23/vulkan-after.jpg)

OpenGL (top) and D3D11 (bottom). The cyan is a placeholder on Aurelia and the bridge, not the water (Handoff):
![](landscape-far-water-2026-12-23/opengl-d3d11-after.jpg)

A 2 km flight at 170 m/s across the region's border, D3D12 (0, 4, 8 and 12 s). No frame in which the distant sea stands out of its neighbours by more
than 3.3 of 255 levels; Vulkan looks the same:
![](landscape-far-water-2026-12-23/d3d12-flight.jpg)

### Cost

Frame times: 2000 x 1125, deferred, GI and reflections on, 300 frames after 700 of warm-up, three paired rounds, order alternating, median of
the pairs' differences (`HE_FAR_WATER` 0 and 1). The far water was drawn in every "with" run (+8 and +40 draws).

| View | D3D12 GPU ms without / with | difference | Vulkan GPU ms without / with | difference |
|---|---|---|---|---|
| Westbruecke, 50 m up | 8.55 / 8.42 | 0.0 (noise 1 ms) | 8.52 / 8.52 | 0.0 |
| Caldor, 1 000 m up | 11.45 / 11.73 | **+0.3** | 9.18 / 9.33 | **+0.15** |

| CPU, `Catania.hlp` | |
|---|---|
| Map from the tiles at start, in the background | 2.6 s the first time, 0.5 s with the file in the OS cache; no `update()` above 0.8 ms |
| All 105 blocks meshed, once | 13 ms (137 000 triangles, 86 000 vertices); a moved region remakes at most four, 0.3 ms each |
| Map in the shipped pack | 1.27 MB of 1.42 GB; made in 0.4 s (cached); 5 ms at start instead of the read |

## Handoff

- **Topic / step:** far water on tile landscapes, step 1 of 2 done
- **Branch:** `claude/landscape-far-water` (local, not pushed)
- **Done:** flat bodies are visible to the horizon with no border at 2 km; an exported game has them in its first frame
- **Verified:** `tests/test_landscape_far_water.cpp` (9 cases: area and closed edges across blocks, edits, stored map, export, depth offset, blending order; breaking
  the block-border rule on purpose fails it); the whole suite, 424 of 424, before the blending order was added, and the tests that touch it after; the pictures and times of section 7
- **Not verified:** Metal (four changed lines, not compiled); an exported game was not started (the export's pack step was run on the real file); smoke in
  front of the sea only by test, not in a picture; a world with more than 256 tiles a side; the merge with a newer `release/0.9.0` (it merges as text, was not built)
- **Seen, not looked into:** Aurelia's far proxy (Vulkan, OpenGL, D3D11) and the bridge (OpenGL, D3D11) are cyan where D3D12 draws them. It looks like the
  placeholder of a material that is still compiling on a backend's first run; not proven
- **Decisions taken:** rivers under 16 fully wet 32 m cells are not drawn far; a pack loses its map when edits are baked into it, an export makes it last
- **Traps:** Release tree `F:\hwfw` with its own `DEPLOY_DIR`; test project `F:\hwfwp`; picture and timing scripts `F:\hwfwt\shots.py`, `tempo.py`.
  Copy Catania without `.ad` / `.ad-spiel` (a junction to the real engine content cache). `sdk_example_project` only passes inside vcvars
- **Next steps:** 1. Step 2, streams: why `buildSurface` grows about tenfold per doubled length (`refineShore`, `streamLineSlopeAt` are the first
  places to time), then Flow + Stream switches for their sheets in `LandscapeWorldProxies`. 2. In the game: drop the painted sea bed
  (`F:\Catania\Tools\kartenbau\main.cpp`, `s5`) and rebuild the pack. 3. A reversed depth buffer would make `drawClip` unnecessary: engine-wide, its own topic
