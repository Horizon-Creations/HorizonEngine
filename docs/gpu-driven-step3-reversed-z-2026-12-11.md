# GPU-driven rendering, step 3: reversed-Z (Metal first)

Topic 384, step 3 of 18. Plan: `docs/gpu-driven-analyse-2026-12-08.md`. Previous step:
`docs/gpu-driven-step2-baseline-2026-12-11.md`.

## What changed

Every Metal camera pass now rasterises with a reversed-Z projection: the near plane lands on
depth 1, the far plane on 0, the depth buffer clears to 0 and the test is `GreaterEqual`.
A 32-bit float depth buffer then keeps distant surfaces apart (float precision is densest near 0,
which is now the far end). Shadow maps keep standard depth (`kMetalClipFix`, clear 1, `LessEqual`),
they are not camera passes.

Before this step the Metal main scene drew with the *unfixed* GL projection: stored depth was GL
ndc z and geometry nearer than about 2x the near plane was clipped. Now the true near plane is the
near plane.

- `HE::reversedZProjection(glProj)` (`ClipSpace.h`) builds the matrix from the GL one in double,
  for perspective (finite and infinite far) and orthographic projections; x and y stay unchanged.
- `MetalRenderer::CameraRasterProj()/CameraRasterViewProj()` are what raster passes use.
- Which matrix where:
  - raster passes (scene, G-buffer, SSAO pre-pass, water refl pre-pass, GI pre-pass, landscape,
    decals, debug lines, previews) take the reversed matrix;
  - anything that reconstructs a position from the depth buffer (DoF, motion blur, caustics, SSAO,
    resolve, SSR, decals, fog, GI/forward reflections, clouds) takes its inverse, and its sky test
    becomes `d <= 0`;
  - matrices used only for xy (temporal reprojection, sky rays, culling, CPU occlusion, lens flare)
    stay GL; so does a preview's `outViewProj` (IRenderer contract).
- Shared GLSL sources (deferred resolve, SSR trace/composite, decals, fog apply) test
  `HE_IS_FAR(d)` / `HE_FOG_SKY(d)`; the Metal compile prepends `#define HE_REVERSED_Z 1`
  (`withReversedZ`), every other backend compiles them as before.
- MetalFX scaler and frame interpolator get `depthReversed = YES`.

## Verification (M5, Release)

- `he_tests`: new case "Reversed-Z projection ..." in `test_gpu_driven_caps.cpp` (near 1, far 0,
  xy unchanged, 10000 m vs 10001 m distinct where `kMetalClipFix` collapses them, infinite far,
  ortho); 37 shader/landscape/deferred/TAA test files green.
- Pixel A/B, `he_shot.py` 21 configurations (SECTIONTEST forward+deferred, DOF, FOG, SSR, GIREFL,
  DECAL, WATER, SKIN, motion blur, TAA, MetalFX, clouds, tile world, instances, ortho, gizmo, MCP
  gizmo, shadow instances, material preview, secondary view), step-2 deploy vs this build, with a
  control (step-2 deploy twice). Every difference is below the control's own (animated sky/stars,
  TAA/MetalFX history), e.g. SSR 247 px > 8/255 vs control 15330, water 639 vs 14508.
  DOF, gizmo, instances, motion blur: max 7/255.
- **Ortho view was broken before** (sphere half clipped to a ghost, depth outside 0..1) and is
  correct now: `scratchpad/rz/ortho_before.png` vs `ortho_after.png`.
- Perf A/B: see table below.

Perf A/B (`he_perf_capture.py --cam 0,25,90,0,-0.25 --warmup 300 --frames 300 --no-counters`,
2840x1528, step-2 deploy vs this build, alternating):

| Scene | fps before (r1 / r2) | fps after (r1 / r2) | GPU ms p50 before | GPU ms p50 after |
|---|---|---|---|---|
| (b) 3000 props | 65.4 / 65.7 | 64.4 / 65.4 | 18.2 / 18.1 | 18.9 / 18.2 |
| (a) 1 M foliage | 53.3 | 51.4 | 21.8 | 21.8 |
| (d) 100k entities | 2.45 / 2.62 | 2.53 / 2.58 | 414 / 385 | 401 / 394 |

No change beyond the run-to-run spread, as expected: reversed-Z changes precision, not work.
Scene (a) only from round 1: from the second capture on, *both* builds load it with no foliage
(visible 0, 120 fps), a state of the copied project, not of this step.

OpenGL and Vulkan (MoltenVK) SECTIONTEST frame before vs after: GL identical (max 0), Vulkan max
6/255 (its own run-to-run noise); neither backend is converted yet.

## Handoff

- **Topic / step:** 384, step 3 of 18 (Hive id 2173), Metal part done; Vulkan, D3D11/12, GL open.
- **Branch / commit:** `claude/project-thread-m36wtj` (pushed with this doc).
- **Done:** Metal renders every camera pass with reversed-Z; shadows unchanged; other backends
  unchanged (the shared shaders only switch under `HE_REVERSED_Z`).
- **Files touched:** `ClipSpace.h` (`reversedZProjection`), `MetalRenderer.mm` (depth states near
  `m_sceneDepthState` creation, all `clearDepth`, `CameraRaster*` before `EnsureTaaTargets`, every
  depth reader listed above), `MetalLandscape.mm` (`Greater`), `MaterialShaderLibrary.cpp`
  (`kFarDepthGlsl`, `withReversedZ`), `FogVolumeShaderSource.h` (`HE_FOG_SKY`).
- **Verified:** as above.
- **Not verified:** a precision witness far from the origin in a rendered frame (the unit test
  covers the math); MetalFX frame interpolation (needs a display, `depthReversed` set by docs).
- **Decisions taken:** convert in the projection, not with `kMetalClipFix` + a depth flip, so one
  matrix per pass; xy-only matrices stay GL to keep the diff small; shadows stay standard depth.
- **Pending:** Vulkan (MoltenVK can verify on the Mac), then D3D11/D3D12 and GL 4.5
  (`glClipControl`), each with the same `HE_REVERSED_Z` define for the shared shaders; GL 4.1 on
  the Mac has no clip control and stays standard.
- **Traps:** scene (a) loses its foliage after the first capture with the copied Präsi project
  (both builds); `HE_DUMP_*` shots of animated skies differ run to run, always take a control pair;
  `he_perf_capture.py --project` wants the `.heproj` file, not the folder.
- **Next steps:** 1. Vulkan: depth clears/compare ops in `VulkanRenderer.cpp`, raster matrices,
  readers, define `HE_REVERSED_Z` in its GLSL compiles. 2. D3D/GL on the PC. 3. Step 4.
