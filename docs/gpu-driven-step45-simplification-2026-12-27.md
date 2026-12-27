# GPU-driven step 45 (PC-B): a simplification that keeps plants full and lets buildings get coarser (2026-12-27)

Hive topic 384, step 45. Witness meshes: copies of Catania's models of 27.12.2026 (`F:\hw384x\cat_src`), largest material part of each.

## What was wrong

| Mesh | Before, at 80 m | Cause |
|---|---|---|
| Wheat 4 x 4 m, 1 428 864 triangles, 420 473 separate pieces | 24 % of the area left | edge collapse lets stalks and grains vanish one by one, nothing gives their area back |
| Old tree, 1 060 032 triangles | 31 % of the area left | the same |
| Castle hall (Palas), 103 586 triangles, 1307 separate pieces | 96 % of the triangles left | see below |

The hall: `clodDefaultConfig` weighs a normal change relative to the **extent of the simplified group** (meshoptimizer scales the
result back to metres under `SimplifyErrorAbsolute`). Rounding off a 5 mm bevel in a 5 m group therefore counted as up to 2.5 m of
error; the first level's median error was 127 mm, with the normal weight off 46 mm. Three smaller causes on top: every UV seam was
protected (39 % of the hall's positions), the additive merge counted each step's error twice, and a group whose bevels cost nothing
but whose stones cost 5 cm had to pay for the stones to reach one half.

## What it does now

`src/HE_Tools/src/MeshSimplify/ClusterDag.h`, clusterlod's build loop with an own simplification step (clustering, partitioning and
border locking are still clusterlod's):

* normal weight 2 in **mean triangle sizes of the group**; UVs weighted in metres of texture slide instead of locked seams;
* a second try at 70 % of the triangles, taken where its error is three times smaller than the 50 % one's;
* **loose pieces grow**: after a collapse, the pieces that are small against its error are widened until the group has its old area
  (blades move their outline in their own plane, stalks and grains scale across their axis). A piece that touches another group's
  border never moves, so cuts stay crack-free. A piece's vertices move, so each cluster keeps its own copy of them;
* error = sum of the steps, times 1.6: the simplifier reports a mean, the worst point of `test_cluster_build`'s sphere lies 1.59
  times further off (92 of 173 clusters were over their error without the factor, 0 with it, worst 0.99).

Tried and dropped: `simplify_dilate_borders` (tree 78 %, wheat 50 % at 80 m, closed stalks untouched); an explicit thinning step
(drop every second piece): its error came out above the collapse's in every group of the three meshes, it was never chosen.

Characters keep their own vertices (`moveVertices` off: their clusters draw the posed copy). GPU foliage drew clusters from the
mesh's own vertices; its arena now brings its own (`ClusterArena::ensureWhole`, bound in Metal, Vulkan and D3D12).

**File format:** same chunk layout, version 4. Version 3 still loads and draws (more triangles, thinner plants), and a pack keeps it
as version 3. Version 2 is refused as before.

## Numbers (CPU, `docs/perf-audit/raw-gpu-driven-step45/clodlab.cpp`, raw: `lab.txt`)

1080 lines, 60 degrees, 1 px error. Cover and RMSE come from a 4x4 supersampled picture of the cut against one of the whole mesh;
the control is the whole mesh moved by a third of a pixel.

| | m | triangles % before / after | area % | cover % | RMSE (control) |
|---|---|---|---|---|---|
| Wheat | 20 | 28.8 / 24.4 | 79.5 / 98.3 | 92.7 / 101.2 | 21.2 / 43.7 (33.8) |
| | 40 | 15.7 / 8.8 | 62.0 / 97.8 | 86.0 / 100.3 | 28.0 / 40.9 (29.9) |
| | 80 | 4.8 / 4.1 | 24.1 / 96.8 | 52.2 / 100.8 | 62.0 / 38.5 (27.7) |
| | 160 | 0.7 / 1.5 | 5.5 / 96.2 | 14.3 / 96.9 | 103.2 / 32.0 (27.8) |
| | 320 | 0.04 / 0.5 | 0.7 / 94.8 | 1.9 / 86.4 | 115.8 / 38.1 (30.9) |
| Old tree | 20 | 20.2 / 23.8 | 88.6 / 94.8 | 95.9 / 98.0 | 13.6 / 11.2 (31.0) |
| | 80 | 2.2 / 5.6 | 31.4 / 91.3 | 55.2 / 97.6 | 51.9 / 18.2 (27.9) |
| | 160 | 0.3 / 1.9 | 6.0 / 89.2 | 14.2 / 93.4 | 81.0 / 28.3 (27.3) |
| | 320 | 0.01 / 0.8 | 0.3 / 88.2 | 0.8 / 89.6 | 86.4 / 29.4 (26.7) |
| Palas | 20 | 100 / 87.6 | 100 / 100 | 100 / 100 | 0 / 3.1 (13.9) |
| | 40 | 100 / 61.7 | 100 / 99.3 | 100 / 99.9 | 0 / 14.9 (18.7) |
| | 80 | 96.0 / 50.4 | 100 / 99.2 | 100 / 100 | 3.8 / 16.6 (25.8) |
| | 160 | 62.1 / 29.0 | 99.8 / 97.4 | 99.9 / 99.7 | 6.8 / 17.2 (33.0) |
| | 320 | 51.6 / 18.1 | 99.7 / 94.7 | 100 / 99.6 | 7.7 / 22.2 (37.5) |

**Worse than before:** wheat at 20 and 40 m has the higher RMSE: fewer, wider blades with the right area flicker more from pixel to
pixel than the thinned-out field did. The field is no longer see-through there, but it is grainier (control 34 and 30).

Build time and size (20 meshes, `asset_compiler --clusters`, 6 at a time, low priority): wheat tile 5.9 -> 8.3 s, 133.9 -> 137.0 MB;
hall 0.9 -> 1.3 s, 17.4 -> 18.1 MB (the 70 % levels); tree 5.6 -> 7.5 s (one run each, other work on the machine), 105.5 -> 105.8 MB. The 1.3 M icosphere: 19.32 B/triangle (19.18).

In the engine (Vulkan on the Radeon iGPU, old against new DAGs, 16 grain tiles): 40 m 1 114 363 -> 1 002 095 camera triangles, shadow
27.8 M -> 16.8 M; 150 m 17 068 -> 164 483 camera triangles (the field was nearly gone), shadow 10.5 M -> 1.3 M. In the village at 70 m a lawn
that had vanished stands again (pictures attached to the topic). 0 validation lines (layer off), 0 errors. **Frame times are not measured here:**
the human's game was running, so nothing ran on the RTX 4070; they follow with step 44's series.

## Handoff

- **Topic / step:** 384, step 45 (PC-B).
- **Branch / commit:** `claude/project-thread-m36wtj`, the commit with this doc.
- **Done:** see "What it does now".
- **Files touched:** `ClusterDag.h` (new), `ClusterBuild.cpp`, `ClusterMesh.{h,cpp}` (version), `ClusterArena.{h,cpp}` (`ensureWhole`), the foliage draws in
  `VulkanRenderer.cpp` (`drawFoliageSlot`), `D3D12Renderer.cpp` (`bindFoliageArena`), `MetalRenderer.mm` (`DrawFoliageSlot`), `tests/test_cluster_build.cpp` (+3 cases).
- **Verified:** `test_cluster_build` 18, `test_foliage_gpu_cull` 3, `test_auto_lod` 22, `test_hpak` 65, `test_contentmanager` 97 cases green; the tables above.
- **Not verified:** Metal (not compiled here); GPU foliage pictures with a grown DAG (follows with the foliage part of step 46); RTX frame times.
- **Decisions taken:** the 1.6 also for plants (without it they had half the triangles, but the tree's RMSE went from 13 to 21 at 40 m).
- **Traps:** a mesh built before this keeps its old DAG until it is rebuilt (step 51); the old editor refuses version 4 and draws such a mesh whole.
- **Next steps:** 1. shadows select 4 to 17 times the camera's triangles in these views (1/8 texel, `HE_CLUSTER_SHADOW_TEXELS`): look at it with step 48.
