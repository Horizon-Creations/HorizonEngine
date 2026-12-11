# GPU-driven rendering, step 3: reversed-Z (Metal and Vulkan)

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
- Pixel A/B, `he_shot.py`, step-2 deploy vs this build, each with a control (step-2 deploy twice).
  Round 2 pins the sky (`TOD=0.5 DAYNIGHT=0 COVERAGE=0 CLOUDMODE=0 STARDENS=0 NEBULA=0 MILKYWAY=0
  AURORA=0`) so the control is tight (max 0..9/255, 0 px > 8/255). 22 configurations: DECAL, GIREFL,
  SSR, FOG, WATER, water at the horizon, SKIN, SHADOWINST, tile world in daylight, TAA still and
  panning (`PANMOVE`), MetalFX, MCP gizmo, rain, glass cube, point/spot shadows, many lights,
  occlusion, selection box, icons, lit world widgets, secondary view. Result: 18 inside the control;
  shadow-instances 8 px, GI reflections 11 px, selection box 1 px > 8/255, all on silhouette pixels
  (the far edge of the ground plane, the rim of a reflected object), i.e. depth values that moved,
  not a pass that broke. Round 1 (animated sky) additionally covered DOF, motion blur, instances,
  gizmo (max 7/255) and the forward path.
- OpenGL and Vulkan (MoltenVK) with the shaders this step touched (`SSRTEST`, `DECALTEST`,
  `FOGTEST`, deferred): GL identical (0/255), Vulkan SSR/decals max 1/255, Vulkan fog differs as much
  between two runs of the *old* build (74/255, 4631 px) as old vs new: its own noise.
- Full `ctest`: 419/419.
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
Scene (a) only from round 1. Later captures of (a) showed 0 visible clusters for *both* builds:
the editor converts the scene's old landscape to tiles on load (moves the world by 500 m) and saves
`Saved/EditorView.json`, whose camera then wins over `--cam`. With that file removed, both builds
again agree (83.3 vs 81.1 fps, GPU 16.7 vs 17.0 ms, same 256 clusters, at the converted camera).

OpenGL and Vulkan (MoltenVK) SECTIONTEST frame before vs after: GL identical (max 0), Vulkan max
6/255 (its own run-to-run noise); neither backend is converted yet.

## Vulkan (commits 59a810c14, b7dd6ea79)

Same scheme as Metal, verified through MoltenVK on the M5:

- `HE::vulkanReversedZProjection(P)` (`ClipSpace.h`) = `reversedZProjection` with y flipped;
  `VulkanRenderer::CameraRasterProj()/CameraRasterViewProj()` replace every
  `kVulkanClipFix * P * V` of a camera pass (scene, landscape, decals, GI and SSAO pre-passes, SSR,
  underwater fog/caustics readers, deferred resolve, motion blur). Cascades and local shadows keep
  `kVulkanClipFix`, LESS, clear 1.
- All 13 camera compare ops are GREATER / GREATER_OR_EQUAL (`VulkanLandscape.cpp` too, except its
  shadow depth-only pipeline); camera depth clears and the G-buffer depth/NDC targets clear to 0.
- `EncodeDecalDepth` used the shadow pipelines for a camera depth: it now has its own GREATER
  twins (`m_camDepthPipeline`, `m_camDepthInstancedPipeline`).
- The SPIR-V compiles of the shared sources (resolve, SSR, decals, fog apply) and the sky's
  clouds-over-geometry variant get `HE_REVERSED_Z` (`reversedZFor`, `HE::withReversedZDefine`);
  the sky's own matrix stays standard, so its geo pass reads `1 - d` (`heSceneDepthToNdc`).
- Hand-written shaders: `postfx_underwaterfog.frag` (near point z = 1),
  `postfx_underwatercaustics.frag` and `taa_static_velocity.frag` (far is 0).
- Fog kernels take `reversedZProjection(P) * V` (y up). World preview: `WorldPreviewFrame::proj`
  is new so the preview draws reversed-Z; its sky keeps `kVulkanClipFix * viewProj`.
- Upscalers: FSR (`FFX_UPSCALE_ENABLE_DEPTH_INVERTED`, frame gen too), DLSS (`Eval::depthInverted`,
  raster matrices for `viewToClip`/`clipToPrevClip`), XeSS (`XESS_INIT_FLAG_INVERTED_DEPTH`, Vulkan
  only). These compile and run only on the PC.

Verification (M5, MoltenVK): pixel A/B over 25 scenarios, each before (step-2 deploy), control
(before again) and after, sky pinned. Identical or at control level: base, forward, decal, SSR,
GI reflections, gizmo, selection box, local shadows, many lights, skinned, tile world (two views),
secondary view, motion blur (18 px vs control 2526), ortho (23 vs 36045), instancing (376 vs
70491), fog (4379 vs 86648), water (68163 vs 66916), waterfar, preview, clouds, TAA (4683 vs
1029, max 78 vs 80, jittered silhouettes). Outside the control: DoF scene 1564 px and shadow scene
373 px, all on edges where two faces of one cube meet (images compared side by side); Vulkan has no
DoF pass. GL and Metal unchanged by this commit (GL clouds/preview at control level, Metal max 2).
`ctest` 419/419.

Frametime, Vulkan/MoltenVK, before vs after, alternating:

| Scene | fps before | fps after | GPU ms p50 before | GPU ms p50 after |
|---|---|---|---|---|
| (b) 3000 props | 36.6 / 35.3 | 37.2 / 35.1 | 26.9 / 27.8 | 26.6 / 28.0 |
| (a) 1 M foliage | 49.2 / 47.9 | 48.0 / 47.7 | 20.2 / 20.5 | 20.7 / 20.4 |
| (d) 100k entities | 5.87 / 6.00 | 6.02 / 5.93 | 171 / 168 | 168 / 170 |

Scene (d) needs `--warmup 300`: with 60 the after build began counting before the scene had
loaded (0 draws, 120 fps) in two runs; with 300 both builds load it.

## Handoff

- **Topic / step:** 384, step 3 of 18 (Hive id 2173), Metal and Vulkan done; D3D11/12, GL 4.5 open.
- **Branch / commit:** `claude/project-thread-m36wtj` (pushed with this doc).
- **Done:** Metal renders every camera pass with reversed-Z; shadows unchanged; other backends
  unchanged (the shared shaders only switch under `HE_REVERSED_Z`).
- **Files touched:** `ClipSpace.h` (`reversedZProjection`), `MetalRenderer.mm` (depth states near
  `m_sceneDepthState` creation, all `clearDepth`, `CameraRaster*` before `EnsureTaaTargets`, every
  depth reader listed above), `MetalLandscape.mm` (`Greater`), `MaterialShaderLibrary.cpp`
  (`kFarDepthGlsl`, `withReversedZ`), `FogVolumeShaderSource.h` (`HE_FOG_SKY`).
- **Verified:** as above.
- **Not verified:** a rendered precision witness. Tried: two 8 km slabs 5 cm apart in a copy of
  the Präsi project (`HE_CONFIG_DIR` + `CAMY=1.5 PITCH=-1`); the project's materials did not give
  two colours that can be told apart where they overlap (MI_Orange showed whether it lay 5 cm below or 0.5 m above MI_Blue, in the old build too; not looked into), so the
  frame proves nothing either way. The unit test covers the math (10000 m vs 10001 m); MetalFX frame interpolation (needs a display, `depthReversed` set by docs).
- **Decisions taken:** convert in the projection, not with `kMetalClipFix` + a depth flip, so one
  matrix per pass; xy-only matrices stay GL to keep the diff small; shadows stay standard depth.
- **Vulkan not verified on the Mac:** RTX/Linux hardware, FSR/DLSS/XeSS with inverted depth
  (Windows-only builds). A Claude on NN-WS03 (Hive job 16182, step 2) measures the PC baseline and
  does the Vulkan A/B plus the three upscalers there: `docs/gpu-driven-pc-measurements-2026-12-11.md`.
- **Pending:** D3D11/D3D12 and GL 4.5
  (`glClipControl`), each with the same `HE_REVERSED_Z` define for the shared shaders; GL 4.1 on
  the Mac has no clip control and stays standard.
- **Traps:** scene (a) loses its foliage after the first capture with the copied Präsi project
  (both builds), see the perf note: delete `Saved/EditorView.json` before every capture;
  `HE_DUMP_*` shots of animated skies differ run to run, always take a control pair;
  `he_perf_capture.py --project` wants the `.heproj` file, not the folder.
- **Next steps:** 1. Read the NN-WS03 results. 2. D3D11/D3D12 (same pattern: `kD3DClipFix`
  sites, compare ops, `HE_REVERSED_Z` in the HLSL cross-compiles, DLSS/FSR/XeSS flags per API) and
  GL 4.5 via `glClipControl`, measured on the PC. 3. Step 4.
