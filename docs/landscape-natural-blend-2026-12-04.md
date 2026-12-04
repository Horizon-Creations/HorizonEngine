# Auto landscape: natural blend inside the rock, no hexagons (2026-12-04)

Asked for: the rock textures change hard along slope lines, and the ground shows a hexagon pattern. A first try
removed the hexagons by not turning the hexes; that showed the textures repeating and was taken back.
Pictures (Mountains, Metal, RVT on): `img-landscape-natural-blend/before-rvt-on.jpg`, `after-rvt-on.jpg`.

## Causes

* Rock sizes (small / medium / large) and the rock edge were smoothsteps of the bare slope: every edge one contour.
* Hexagons, two causes:
  1. Grass and Dirt drew a variant per hex (known, `landscape-rock-by-slope-2026-11-04.md`).
  2. The normal arrays lean: the 1x1 mip of the Mountains rock slices is (0.11, 0.10), (0.03, 0.00), (0.13, 0.13)
     instead of (0, 0). A turned hex turns that lean with it, so every hex was lit differently. Unlit albedo
     (`AUTOLAND=basecolor`) has no patches, `AUTOLAND=normal` shows one flat tint per hex; turning the normal back the
     other way round or `Height Blend = 0` changes nothing.

## What changed

* `MaterialGraph.cpp`: `Normal Map Array Bombing` has a new last pin `Level`. Wired, every hex's normal loses the
  slice's mean (`textureLod(..., 32.0)`, the last mip level) before it is turned back. Unwired: the text it always had.
  Needs a full mip chain (on a single level the mean is the texel itself and the normal comes out flat).
* `AutoLandscapeMaterial.cpp`
  * every bombed normal read has `Level` wired; the hexes are turned as before;
  * Grass / Dirt variants by patch (`byPatch`): two world noises (16 m, 23 m) pick variant 0 / 1 / 2, each variant's
    read behind the If of its patch, as the rock sizes are. Fixed at three variants;
  * rock sizes: `sizeIn = rockSlopeIn + (fbm(7 m) - 0.5) * 0.3 * Slope Breakup`, and both size ramps take the height
    bias of the two rocks (gate margins widened by the largest bias);
  * `rockSlopeIn = slope * (1 + (fbm(18 m) - 0.5) * Slope Breakup)` feeds the whole rock rule (belt, rock, sizes, the
    live `rockL`); snow and puddles keep the true slope. New parameter `Slope Breakup` (default 1; 0 = the old slope
    lines), `kAutoLandscapeParamCount` 15 -> 16;
  * `Bombing Cell` default 0.5 -> 1.0, range up to 4.
* The five `M_AutoLandscape*.hasset` regenerated (`landscape_tex_gen <Materials> --material [--group G]`; the mix:
  `--mix` into an empty folder and copy the material only, the fat arrays are not rewritten that way).

## Handoff

* **Verified:** Metal forward, Mountains + Grassland, RVT off and on, top-down / oblique / steeper slope, pictures looked
  at (`cap158auto.sh ... -- FRAMES=300..600`; with fewer frames the picture is flat grey, the pipeline is still
  building). Old material in the same build as the control (hexagons are back). `he_tests`: landscape, material, RVT
  and HLOD files 505/505; whole run before the last test edit: only the pinned counts failed, plus one
  `test_collab_controller` case that passed alone (flaky, unrelated).
* **Not verified:** deferred, OpenGL / Vulkan / D3D pictures (HLSL and SPIR-V of the graph cross-compile in the tests);
  Forest, Desert and Mix pictures; GPU time (per pixel: 3 more fbm, 9 to 18 reads of a 1x1 mip level; with RVT on that
  is page painting, not per frame); the `RVTDRIVER` witness ran but its numbers were not evaluated.
* **Known gaps:** `GiAutoLandscape.cpp` (GI colour) and `LayerMeshPresets.h` (meshes by slope) still use the bare slope
  line. The snow line is still a straight height line. The lean is in the packed arrays; `Level` hides it in bombed
  reads only, the unbombed read (`Texture Bombing` off) is lit slightly tilted as before.
* **Next steps:** look at it in the real project; measure with `he_perf_capture.py`; EngineContent upload of the five
  materials (needs the owner's go).
