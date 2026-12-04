# Auto landscape: natural layer blend, no hexagons (2026-12-04)

Asked for: the layers change hard along the slope line, and the ground shows a hexagon pattern.

## What was wrong (Metal witness, RVT off)

* The rock rule (dirt belt, rock, rock sizes) read the bare slope, so every edge was one slope contour.
* Hexagons, three causes on top of each other:
  1. Grass and Dirt drew a variant per hex (known, `landscape-rock-by-slope-2026-11-04.md`).
  2. Every hex was turned at random. The rock / dirt normal maps do not average to straight up, a turned hex turns
     that lean with it, so each hex was lit differently. Unlit albedo (`AUTOLAND=basecolor`) shows no patches;
     turning the normal back the other way round changes nothing; `Height Blend = 0` changes nothing.
  3. The cells themselves are hexagons, so whatever differs per hex reads as one.

## What changed

* `AutoLandscapeMaterial.cpp`: `rockSlopeIn = slope * (1 + (fbm(18 m) - 0.5) * Slope Breakup)` feeds everything of the
  rock rule (gates and ramps alike, also the live `rockL`); snow and puddles keep the true slope. New parameter
  `Slope Breakup` (default 1, 0 = old edge), `kAutoLandscapeParamCount` 15 -> 16.
* Grass / Dirt variants by patch (`byPatch`): two world noises (16 m, 23 m) pick variant 0 / 1 / 2, each variant's
  read behind the If of its patch, as the rock sizes are. Fixed at three variants.
* Bombed reads of this material: no turn per hex (`p[0] = 0`), `Bombing Cell` default 0.5 -> 1.0 (range up to 4).
* `MaterialGraph.cpp`: `heBombWarp` bends the cells of `heBombGrid`, `heBombGridV` and `heBombCells` with a smooth
  noise from the same integer hash. EVERY bombed material's text changes (pipeline caches rebuild).
* The five `M_AutoLandscape*.hasset` regenerated (`landscape_tex_gen <Materials> --material [--group G]`; the mix:
  `--mix` into an empty folder, copy the material only, the fat arrays are not rewritten that way).

## Handoff

* **Verified:** Metal, forward, RVT off, Mountains + Grassland, top-down and oblique, before / after pictures looked at
  (`cap158auto.sh ... -- FRAMES=300`, `HE_RVT=0`; without FRAMES=300 the picture is flat grey, pipeline still building).
  `he_tests` whole run: 3 failures, all pinned counts / one text hash, updated; landscape + material tests 400/400 after.
* **Not verified:** RVT on (pages), deferred, OpenGL / Vulkan / D3D pictures (the HLSL and SPIR-V of every node still
  cross-compile in the tests), the Mix and Forest / Desert pictures, GPU time (up to 4 more integer hashes per grid for
  the warp, variant reads are gated), the far-landscape HLOD bake (rebuilds from the same builder).
* **Left over:** top-down from 18 m the ground shows a faint regular grain at about 1 m (seam contrast loss of the
  grid); the snow line is still a straight height line; EngineContent upload of the five materials not done.
* **Next steps:** look at it in the real project with RVT on; measure with `he_perf_capture.py`; upload after that.
