# GPU-driven rendering, step 3: reversed-Z (Metal, Vulkan, D3D12, D3D11, OpenGL 4.5+)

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

## D3D12, D3D11 and OpenGL 4.5+ (Windows PC, RTX 4070)

Same scheme. `reversedZFor` (`MaterialShaderLibrary.cpp`) now also covers HLSL (D3D11 and D3D12 share it) and
GLSL 4.10 when GL runs reversed (`MaterialShaderLibrary::SetGlReversedZ`, set once by `OpenGLRenderer`).

**D3D12 / D3D11.** Both drew the scene with the unfixed GL matrix before (stored depth = GL ndc z, near half
of the range lost). Now:

- `CameraRasterProj()/CameraRasterViewProj()` = `HE::reversedZProjection(P) * V` (D3D NDC y is up, no flip).
  Every camera pass uses it, every reader of the depth buffer its inverse. Camera depth and the G-buffer
  depth/NDC targets clear to 0 (D3D12 optimized clear value too); every camera compare is GREATER /
  GREATER_EQUAL (scene, landscape, decals, GI and ViewPos pre-passes, velocity). Cascades, local shadows and
  the landscape shadow layer keep `kD3DClipFix`, LESS, clear 1 (D3D12: the shadow `depthPSO` is derived from
  the scene PSO and sets LESS itself now; D3D11: its own `shadowDepthState`).
- `HlslSources.h`: sky VS z = 0, underwater fog near point z = 1, caustics `d > 0`, static velocity `d <= 0`.
  Resolve, SSR trace, decals, fog apply and the sky's clouds-over-geometry variant compile with
  `HE_REVERSED_Z`; the sky keeps its standard matrix (`inverse(kD3DClipFix * skyVP)`), its geometry pass reads
  `1 - d`, as on Vulkan.
- Landscape provider gets `zeroToOne = true` for camera passes. `vkls::velocityClip(clip, reversedZ)` takes the
  convention now: the shared helper pulled z *away* from the camera, which under reversed-Z lets the ground
  fail its own velocity depth test (all four callers pass it, Vulkan too). Preview `drawVP` is reversed.
- Upscalers: DLSS `depthInverted = true` with raster matrices for `viewToClip`/`clipToPrevClip`; FSR
  `*_ENABLE_DEPTH_INVERTED` (upscale and frame-gen contexts); XeSS `XESS_INIT_FLAG_INVERTED_DEPTH` (the old
  `2fn/(f+n)` workaround for half-range depth is gone, FSR gets the true near/far); XeSS-FG
  `XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH` plus the raster projection in its tags.

**OpenGL.** Reversed-Z only where `glClipControl` exists (GL 4.5 or `GL_ARB_clip_control`, loaded by hand on
4.3/4.4) and `HE_GL_NO_CLIP_CONTROL` is not `1`; decided once in `Initialize`, logged as
`OpenGLRenderer: reversed-Z on|off (reason)`. macOS GL 4.1 never takes it.

- `DrawScene` holds `SetCameraDepth(true)` (RAII): `glClipControl(ZERO_TO_ONE)`, `glClearDepth(0)`,
  GREATER/GEQUAL, D32F for the HDR, G-buffer, GI and SSAO depth targets. The shadow branch flips to standard
  and back; previews, thumbnails and the UI outside `DrawScene` stay standard.
- Hand-written GLSL (DoF, motion blur, SSAO position, caustics) gets a macro prelude (`ReversedZSource`:
  `heGlNdcZ`, `heGlIsFar`, `HE_GL_NEAR_NDC_Z`); resolve/decal/SSR depth params are (1, 0) instead of (2, -1);
  fog keeps the GL matrix with z = 1 - 2d; the sky (`SkyShaderSource.h` GL block: `1 - 2d`, `d <= 0`) draws with
  GEQUAL + `glDepthRange(1, 0)`; landscape `Shading::reversedZ`. Culling keeps the GL matrix (`viewProjGL`).

### Verification (RTX 4070, Release, deploy `F:\hw384t`, scratch config)

Pixel A/B per scene: before (tip `a146bde98`, run twice = control) and after, `HE_SKY_TIME=30`, sky pinned.
Numbers are pixels differing by more than 2/255 (max channel difference in brackets). The control pair was
identical in every scene except FSR.

| Backend | Scenes | After vs before |
|---|---|---|
| D3D12 | 22: section, decal def/fwd, SSR, GI refl, fog, water x4, ortho, motion blur, TAA, skin x2, tile world x2, preview x2, DoF x2 | at most 33 px (27): fog 13, tile world 33, skin 9, decal fwd 2, the rest 0-1 |
| D3D11 | same 22 | at most 33 px (27): fog 23, tile world 33, decal fwd 2 |
| OpenGL, reversed-Z on | same 22 | at most 35 px (7), except SSR 3334 (5), GI refl 5273 (5), ortho 28709 (20) |
| OpenGL, `HE_GL_NO_CLIP_CONTROL=1` | same 22 | **0 px (0) in all 22**: the fallback is bit-identical |
| Vulkan vs tip | same 22 | 0 px (0) in all 22 |

The three OpenGL outliers are depth quantisation, not geometry: in ortho the *before* frame shows concentric
rings of the 24-bit depth (contrast stretched 4x), after is smoother; SSR and GI refl differ on thin horizontal
bands (max 5/255) inside a faint haze rectangle. D3D12/D3D11 have no DoF pass (6 / 0 px).

Upscalers, pixels after vs before [control], scale 1 / 0.67 for the still frame; the pan is 16 frames,
`PANMOVE=0.15`, scale 0.67:

| | D3D12 still | D3D12 pan | D3D11 still | Vulkan still | Vulkan pan |
|---|---|---|---|---|---|
| FSR | 0 [0] / 0 [0] | 20 [21] | - | 1 [0] / 1 [1] | 37 [33] |
| DLSS | 1 [0] / 0 [0] | 5 (max 8) [0] | 0 / 0 | 0 / 0 | 0 [35] |
| XeSS | 0 / 0 | 310 (max 13) [0] | - | 0 / 0 | 405 [380] |

The three modes really ran: their frames differ pairwise by 5.0-5.8 k px and the log has
`XeSS 2.0.2 Quality`. The XeSS pan difference sits on the sphere contour plus faint speckle, no trail or ghost.
OpenGL render scale 0.67 (FSR 1): 1 px (7). **No negative control** (a deliberately wrong depth flag) was run:
the pan frames say "no ghosting visible", not "a wrong flag would have shown".
Landscape TAA velocity (`velocityClip`), still / panning / motion blur: D3D12, D3D11, Vulkan at most 5 px,
OpenGL at most 100 px (5).

`ctest` 420 of 422. `test_input_gamepad` (real pad on this PC) and `test_shortcuts_ui` (`persisted()` empty
under a scratch HOME, documented since 2026-10-29) fail as before. New `tests/test_reversed_z.cpp`, three cases:
`velocityClip` direction in both conventions; the GL switch changes the shared GLSL 4.10 compile and off gives
the old text back; **Z-fighting on a D3D11 WARP device**: two surfaces 2^-10 m (about 1 mm) apart at 5 km, far
drawn first. The old D3D depth (GL matrix, LESS, clear 1) and the 0..1 shadow depth reject the near surface as
equal; reversed-Z (GREATER, clear 0) draws it; at 100 m apart all three show it. Float32 reversed-Z resolves
about 0.6 mm there, so 1 mm is near the limit (the gap is a power of two: exactly two float steps of a vertex z).

Frametime, interleaved before/after, 3 reps each; paired mean delta after - before (fps; GPU ms p50):

| Scene | D3D12 | D3D11 | OpenGL |
|---|---|---|---|
| a 1 M foliage | +13.7; -1.96 | +6.3; -1.16 | +0.9; -2.63 |
| b 3000 props | -31.8; +0.15 | -5.3; +0.04 | -7.6; 0.00 |
| d 100k entities | -5.6; +0.26 | -4.1; +0.83 | +4.9; -1.05 |

**Read with care:** a game (VALORANT) held the GPU at 78-97 % during all pairs (seen afterwards with nothing of
ours running), and D3D12 a ran at 47 fps in rep 3 for both builds against 77 in rep 1. The deltas change sign
between scenes and reps: no cost signal either way, but not comparable with the tier table of the
PC-measurements doc. Raw: `F:\hw384x\raw_rz\runs.csv` on the PC.

**D3D12's 2-8x tris/draws were counting, not work.** `statDraws/statTris` also counted every shadow-layer
caster in `renderDepthLayer`; D3D11, OpenGL and Vulkan count scene draws only. The two counting lines are gone:
D3D12 now reports 5 / 3 / 3 draws and 3.15 M / 0.22 M / 6.64 M tris for a / b / d, the same as D3D11 and OpenGL
(before: 15 / 9 / 9 and 9.75 M / 1.70 M / 13.6 M).

## Handoff

- **Topic / step:** 384, step 3 of 18 (Hive id 2173): Metal, Vulkan, D3D12, D3D11 and OpenGL 4.5+ done.
- **Branch / commit:** `claude/project-thread-m36wtj` (pushed with this doc).
- **Done:** every camera pass of Metal, Vulkan, D3D12, D3D11 and OpenGL (with `glClipControl`) is reversed-Z;
  shadows keep standard depth. OpenGL without it (macOS 4.1, `HE_GL_NO_CLIP_CONTROL=1`) is the old path:
  0 px difference over 22 scenes on this PC.
- **Files touched (D3D/GL part):** `D3D12Renderer.cpp` (`CameraRasterProj` in the Impl, camera PSOs, clears,
  shadow `depthPSO` LESS, upscaler block, `statDraws` in the shadow loop), `D3D12Landscape.cpp`,
  `D3D11Renderer.cpp` (`shadowDepthState`, depth states), `D3D11Landscape.*`, `D3D12Fsr.cpp`, `XessSr.cpp`,
  `XessFg.cpp`, `StreamlineDlss.h`, `OpenGLRenderer.*` (`SetCameraDepth`, `ReversedZSource`, `Initialize`
  switch), `OpenGLLandscape.*`, `SkyShaderSource.h` (GL block), `HlslSources.h`, `MaterialShaderLibrary.*`
  (`reversedZFor`, `SetGlReversedZ`), `VulkanLandscapeLayout.h` (`velocityClip`), `tests/test_reversed_z.cpp`.
- **Verified:** as above (Release build, `ctest` 420/422, pixel A/B with control, three upscalers, Z-fight test).
- **Not verified:** macOS GL 4.1 itself (no Mac here; the prelude of the hand-written shaders is compiled by
  NVIDIA's GLSL and was bit-identical, the CI Mac job compiles it with Apple's); AMD / Intel GPUs (FSR on the
  AMD iGPU via `HE_D3D_ADAPTER=amd` not run); XeSS-FG and DLSS frame generation (need a display); a wrong-flag
  negative control for the upscalers; frametime on an idle GPU (see the warning above); the FSR assumption that
  it treats near and far symmetrically (the pan frames match the control, that is all).
- **Decisions taken:** convert in the projection (one matrix per pass); GL switches the whole camera
  convention per pass (`SetCameraDepth`) so the shadow sampling code stays bit-identical; the sky keeps its
  standard matrix on every backend; `velocityClip` takes the convention instead of a second helper; D3D12's
  counters count scene draws only (changes the numbers of every earlier D3D12 table).
- **Traps:** float32 reversed-Z resolves about 0.6 mm at 5 km, a 1 mm test gap needs to be a power of two;
  a D3D11 test shader that reads a cbuffer colour needs `PSSetConstantBuffers`, not only the VS one; OpenGL
  A/B diffs in ortho are the *old* 24-bit depth banding; delete `Saved/EditorView.json` before every capture;
  `HE_DUMP_*` shots of animated skies differ run to run (pin the sky, take a control pair); someone else's
  game on this PC makes every frametime noisy (check `Get-Counter '\GPU Engine(*)\Utilization Percentage'`).
- **Next steps:** 1. Step 4. 2. Re-measure the three-backend frametime on an idle GPU (`F:\hw384x\runpair.py`,
  `ab2.py`: scripts stay on the PC). 3. Run the AMD-iGPU FSR pan once. 4. When a Mac is at hand: CI result of
  the GL 4.1 compile.
