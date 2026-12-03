# 3D clouds: visual pass, and how to render the volumetrics for less (2026-12-03)

Realistic 3D clouds (`cloudMode 1`, style 1). Witnesses: `docs/clouds-visual-pass-2026-12-03/*-before.jpg`
and `*-after.jpg` (Metal, M5, cloud quality High as the dump's sky sets it, `HE_SKY_TIME=30`, camera on the
ground). "Before" is the release shader.

## 1. What changed in the look

| Change | Where | Why |
|---|---|---|
| The mist skirt is gone | `cloudBodyReal` | The 0.17 veil in the zone the carve cut away filled the gaps between the lobes with grey fog: the clouds read as one smeared mass. It also drew thin dark arcs on cloud tops (a shadowed veil in front of the lit cloud behind). Without it the lobes stand apart and there is sky between the formations. |
| Aerial perspective reaches 2.25x further | `hazeFar`, `maxDist * 0.45` | With `maxDist * 0.20` (2400 units) the nearest cloud seen from the ground was already a fifth sky colour and one at 1500 units almost half. |
| The body is one narrow threshold over envelope + body noise | `cloudBodyReal`, `env` | Second run: the clouds were smooth balloons. The dome clouds (`noon-dome-reference.jpg`) get their ragged, lumpy look from one narrow threshold over coverage + noise; the 3D field multiplied a smooth envelope by a wide body term and only scored the skin with the carve. Now the noise moves the surface itself (lumps of 60 to 125 units on a 300 unit cloud). |
| The density rises over a short stretch | end of `cloudBodyReal`, `smoothstep(0.0, 0.55, x)` | A cloud has a surface instead of a fuzzy halo, so the lumps are lit as lumps. |
| More light contrast | `lit` floor 0.50 -> 0.42, height ramp 0.40..1.22 -> 0.34..1.26 | Darker hollows and undersides against brighter crowns. |

The ground cloud shadows use the same field, so they lose the faint fringe of the skirt too.
Classic clouds, the dome and the overcast deck are untouched.

Why the "billow" could not do it: the Worley channel of the noise volume has 48 cells across 256 units, so
at the frequencies the field uses its lobes are 250 to 550 world units, the size of a whole cloud. Tried and
dropped in the second run: a stronger carve, a lower billow frequency, and the billow displacing the outline
and the crown height (all left balloons).

Price of the sharper surface: more dither grain on cloud edges and on the far band, most at quality Low
(a dump is one frame without temporal filtering; the low-res reprojection path was not looked at).

Tried and dropped: stretching the per-pixel surface relief to `maxDist * 0.22`. At a distance its lumps
smear into a marbled pattern on the undersides of a dense deck.

## 1b. Variation and movement (third run)

Before, the weather map and the body scrolled through their noise at 0.02 units/s, as fast as the default
wind moves the clouds (0.025): without wind the whole sky re-rolled within a minute, every cloud boiling
at the same rate. Now (`evolution-t030s.jpg` .. `t210s.jpg`, no wind, same camera):

| Change | Where | Effect |
|---|---|---|
| Weather map scrolls at 0.003 | `cloudColumnReal`, `cover` | A formation stays the same formation for minutes. |
| Formation field 0.14 -> 0.34, slower | `form` | The life cycle: a cloud grows out of clear sky and dissolves where it stands. |
| Tower height drifts | `macro` gets a time term | A formation towers up and sinks back. |
| Character per formation, slow in space and time | new `kind` (third component of the column value) | From compact heaps with full shoulders and even flanks to ragged ones that taper to a point; it drives the crown taper (0.72 .. 0.38 of the tower) and the lump strength (0.65 .. 1.30). A cloud passes from one into the other. One more fetch per weather-map evaluation (9 -> 10). |
| Lumps rise | `body` noise, sign of the scroll, 0.008 | Lumps well up from the base and vanish in the crown, as convection does, instead of sinking. |

All rates scale with `cloudEvolution`. The cloud shadows follow.

## 1c. Soft outlines (fourth run)

The outline was a hard, grainy line (`edge-crop-before.jpg` / `edge-crop-after.jpg`, `noon-soft-edges.jpg`,
`dusk-soft-edges.jpg`). Now a thin veil (density up to 0.09) lies just below the shape threshold
(`cloudBodyReal`, `veil`: shape 0.23 .. 0.30), and the threshold moved from 0.28 to 0.30 so the clouds keep
about their size. It follows the shape itself, so it feathers the outline without the grey fog between the
formations that the old skirt (0.17, in the whole carved zone) made. The surface is a little smoother for it.

Fifth run: the veil read as a second, greyer cloud around the white one. Two changes close the step:
the body rises out of the veil (`veil + 0.30 * env * env`, the envelope before the carve, as a floor under
the carved density), and the powder floor of `lit` is 0.85 instead of 0.42 for the thinnest density
(`applyClouds3DReal`), so the veil is as bright as the cloud it surrounds. The creases are shallower for it.

What did not soften the edge, and why the veil is the lever: the density goes from nothing to opaque within
a few units, so the view march resolves the outline by dither only. A quarter of the extinction, an opacity
toe for thin density, wider ramps (`smoothstep(0.0, 0.70, x)`, window 0.20 .. 0.62) and a veil inside the
carved zone all left the outline as it was. A symmetric wider window (0.14 .. 0.68) and a veil wider than
0.10 of the shape fill the whole envelope: haze between the formations, clouds twice the size. A veil of
0.05 with a squared falloff stands around the cloud as a grey bubble with its own edge (the dust cut
`smoothstep(0.0, 0.05, dens)` in the march clips its tail).

## 2. Where the cost is (texture fetches, counted from the shader)

One evaluation of the Realistic field is 17 fetches of the 3D noise: 9 for the weather map
(`cloudColumnReal`: 2 warp, 4 cover octaves of which 2 are weighted zero, macro, Worley, formation) and 8
for the body (`cloudBodyReal`: 4 cover octaves, 3 billow octaves, 1 crease Worley).

Per lit view step at High: 8 (body) + 9 / K (weather map, every Kth step) + 1 (fine octave) + the sun march,
**6 x 17 = 102**. At Medium and Low the sun march is 3 x 17 = 51. The sun march is 80 to 90 % of the fetches
of a lit step. The march itself is 32 to 128 steps (High), so a pixel through a thick cloud costs thousands
of fetches until it goes opaque.

Measured before (Thema 338, `docs/cloud-prepass-metal-ab-2026-11-08.md`): the quarter-resolution pre-pass
alone is about 5 ms on the M5. PR 221 adds a full-resolution march over every pixel that has geometry
behind it while the 3D clouds are on.

## 3. Done in this step

* **Sun march stops once the ray is opaque toward the sun** (`od > 4.0`): the multi-scatter sum is then
  under 1 %, and every further step is a full field evaluation. Not measured in milliseconds (GPU time on
  this Mac scatters by +-0.5 ms); the image changes by noise only.

## 4. Proposals, by gain per effort (none implemented)

1. **Sun light from a volume instead of a march.** The cloud-shadow map already integrates the same field
   top-down for the ground. Extend it to a small 3D texture of optical depth toward the sun (for example
   128 x 128 x 16 over the slab around the camera, refreshed over several frames, the sun moves slowly).
   The sun march becomes one fetch: 102 -> 1 per lit step. The volumetric fog and the god rays can read
   the same volume, so clouds would finally shadow the fog for free. Needs a new texture and pass on
   five backends.
2. **Bake the weather map.** `cloudColumnReal` depends on x/z and time only. A 2D texture (cover, macro)
   around the camera, redrawn when the wind has moved it a texel, turns 9 fetches into 1, in the view
   march, the sun march and the cloud-shadow map alike. Also the natural hook for painted weather.
3. **Cheaper field in the sun march** (shader only, no new resource): beyond the first step the sun
   samples lie 30 to 300 units apart, far coarser than the fine octaves. Dropping the two fine cover
   octaves, the fine billow octave and the crease Worley there is 17 -> 12 fetches. Changes the shading
   slightly, so it wants a look at High before and after.
4. **Clouds over geometry at reduced resolution.** The pass of PR 221 marches at full resolution. March it
   in the quarter-resolution pre-pass against a downsampled depth (the farthest of the four) and upsample
   depth-aware; a full-resolution march only where the depths in the 2x2 block disagree (silhouettes).
5. **Amortise the pre-pass** (the open decision from Thema 338): checkerboard or every second frame with
   the existing reprojection. Halves the cloud cost on Metal; needs an eye on fast camera turns.
6. **One froxel grid for fog and near clouds.** Inside or just under the deck the cloud is fog. Injecting
   the cloud density into the fog volume near the camera and starting the cloud march behind the fog's far
   plane removes the most expensive samples (fine mode, near the camera) and makes geometry sink into
   the cloud with the fog's own depth handling.
7. **Empty-space skipping with the weather map** (after 2): the baked map gives the highest tower per
   texel; a coarse max-mip lets the march jump clear sky in large steps, which is most of a fair-weather sky.

Order suggested: 3 (an afternoon, shader only), then 2 and 1 together (they share the "bake around the
camera" plumbing and give the largest cut), then 4.

## Handoff

- **Topic / step:** 3D clouds, visual pass (follows PR 221)
- **Branch / commit:** `feature/clouds-visual-pass`, stacked on `feature/volumetric-clouds-scene-depth` (pushed: yes)
- **Done:** Realistic 3D clouds are sharper and more contrasted (section 1); the sun march ends early in
  opaque cloud.
- **Files touched:** `src/HE_Rendering/include/HorizonRendering/SkyShaderSource.h` (`cloudBodyReal` end,
  `applyClouds3DReal`: sun march, `lit`, height ramp, `hazeFar`) and the mirror in
  `src/HE_Rendering/src/Backends/Metal/MetalRenderer.mm` (~5118, ~5510 to 5570).
- **Verified:** a time series at 30/50/90/210 s without wind and two frames with the default wind; Metal frames at noon, sparse, dusk (`TOD=0.742`), dense, overcast, quality Medium and Low; the geometry pass of PR 221 with
  the new look; `validate_embedded_shaders.py` (67 compile); full `ctest` 416/416.
- **Not verified:** GL, Vulkan, D3D11, D3D12 at run time (same GLSL source, compiled only). GPU time of
  the early-out. The low-res path by eye. The ground cloud shadows with the new shape (the witness had no cloud over the plate). The look in the user's own scenes.
- **Decisions taken:** mist skirt removed rather than thinned (at 0.05 the dark arcs were still there).
- **Decisions suggested, not taken:** section 4.
- **Traps:** `HE_DUMP_CLOUDQUALITY=2` changes nothing in a dump, the dump's sky is already High; use 0 to
  see a difference. Dusk is a narrow window: `TOD=0.72` is day, `0.755` night. A Metal-only shader edit
  rebuilds in 20 s, so tune there and mirror into `kSkyFS` afterwards.
- **Fourth run (soft outlines, section 1c):** `cloudBodyReal` in both files (`shape`, `veil`, threshold 0.30).
  Verified: Metal noon, sparse, dense, overcast, dusk; 67 shaders compile; full `ctest` passed. Not verified:
  the other four backends at run time, the low-res path, cloud shadows (the veil casts a faint fringe again).
- **Next steps:** 1. The user looks at the before/after pairs and their own scenes.  2. Section 4, item 3.
