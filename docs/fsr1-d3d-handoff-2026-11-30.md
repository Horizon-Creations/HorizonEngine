# FSR 1 and render scale on D3D11 / D3D12 (topic 356, steps 3 / 7 / 11 for the D3D backends), 30.11.2026

Branch `local/356-hlsl` (worktree C:/hw356h, from 14d389b6a), build tree C:/hw356hb (Release, private deploy). Contract:
docs/upscalers-fsr-dlss-xess-plan-2026-11-27.md, section "FSR 1 and render scale on every Windows backend".

## Handoff

- **Shared** (`c553f1dd8`): `src/HE_Rendering/src/Backends/D3D_Shared/Fsr1Hlsl.h` — `kFsr1EasuHLSL`, `kFsr1RcasHLSL` (ps_5_0,
  `main`, 4 uint4 at b0 = `HE::Fsr1::easu/rcas`), `Fsr1Include` (ID3DInclude over `Fsr1::headerText`). Both backends link
  `he_fsr1` (src/HE_Rendering/CMakeLists.txt:282, :342). `scripts/validate_embedded_shaders.py` lists the file and passes
  `/I vendor/fidelityfx-fsr1` to every fxc job. tests/test_fsr1.cpp: new Windows case compiles both through the real handler
  and checks they fail without it.
- **D3D12** (`b4fcd0fef`, D3D12Renderer.cpp): SRV slots 16/17 + members :1934; `sceneSizeFor` :2185 (temporal upscaler OR
  `fsr1Ready`); `fsr1LayoutStale` :2192 (also in both recreate checks :15697, :15727); `createPostFXResources` :2304 sets
  `fsr1Layout` = scaled && !upscalerFrame(), bloom/LDR at the scene size, `fsr1In` (scene) + `fsr1Mid` (display) instead of
  `fsrOut`; pipelines :2726 (own root sig: 16 constants, t0, linear clamp); `runPostFX` tail at `tailW/H`, AA pass into
  `fsr1In`, EASU/RCAS block :3438; mip bias `fsr1Bias` :13346 (`UpscaleMipBias + 1` = log2(render/display));
  `supportsRenderScale` :16182. Temporal path untouched (`tailHdr()` = fsrOut only outside `fsr1Layout`).
- **D3D11** (`3b1f70cf8`, D3D11Renderer.cpp): members/`sceneSizeFor` :1792 (needs `fsr1Ready`, not in a still, not with
  DLSS); `createHDRTargets` makes fsr1In/fsr1Mid :2569; shaders :4766; `createViewportRT` depth + chain at the scene size
  :4917; `DrawViewportFrame` :9768 (scene + chain at sw x sh, UI at `uivp`), EASU/RCAS :10179; recreate checks :10299,
  :10326; `RenderSceneImage` still unscaled + live scene size restored :11360; `supportsRenderScale` :10436.
  **Mip bias wired**: `texBias` -> `f.giParams.w` (kSceneHLSL `SampleBias` :752, :955) and `lit.giParams[3]` (HE_TEX_BIAS) :8279.
- Witness switches: `HE_FSR1_EASU=0` / `HE_FSR1_RCAS=0` (pass -> linear blit), `HE_FSR_MIPBIAS=0` now also on D3D11.

**Verified** (RTX 4070, hidden editor dumps `HE_DUMP_SHADOWINSTTEST` + SKYTEST 1280x720, tools in C:/hw356hb/tools, frames in
C:/hw356hb/caps; "below sky" = rows 216..719):
- Scale 1, pre build (same tree before the change) vs new: 0 of 645120 px differ below the sky except one px (105,220) by 1
  in the horizon haze (sky clock; startup is ~65 ms longer). Pre vs pre: 0. FXAA and TAA, both backends; MIPTEST (textured,
  bias path) 0 px on both. Scale 1.25 = scale 1 (0 px below the sky, no FSR 1 line).
- Scale 0.5, FXAA / SMAA / TAA / Off: `D3D1xRenderer: FSR 1 (EASU + RCAS) 640x360 -> 1280x720` once; whole frame filled
  (0 black px); TAA resolves at 640x360. Motion blur at 0.5 changes the frame (yaw step) on both, D3D11 = D3D12 (16 px, max 2).
- EASU vs bilinear (same frame, RCAS off): mean luma gradient in the cube band box (280,255)-(960,360) 2.599 vs 2.508 (+3.6 %),
  32k px differ. RCAS sharpness 0 vs 1: gradient 2.680 vs 4.037, 633k px differ. Both backends give identical numbers.
- Mip bias 0.5 vs `HE_FSR_MIPBIAS=0`: MIPTEST (built-in material, `SampleBias`) mean|d| 1.52, 190k px on both; D3D11
  painted LANDSCAPELAYERS terrain (graph material, HE_TEX_BIAS) 0.48, 396k px.
- Scene features at the scene size, on-minus-off at 1.0 vs 0.5 (mean|d|, same quadrant split): D3D11 deferred 9.89 / 9.88,
  GI 1.14 / 1.34, SSR (SSRTEST) 0.94 / 0.73, decals 14.93 / 14.94; D3D12 deferred 9.89 / 9.88. UITEST 0.5 vs 1.0: 0 px on both.
- D3D12 FSR 3.1 / DLSS / XeSS at 0.5 log their own lines (`FSR 3.1.6 active (640x360 -> 1280x720…)`, `DLSS 310.9.16
  Performance`, `XeSS 2.0.2 Performance`), no FSR 1 line; pre vs new 0.029 / 0.036 / 0.017 mean = their run-to-run noise
  (pre vs pre 0.029 / 0.057). D3D11 DLSS at 0.5 stays `DLSS active (1280x720, DLAA)`, no FSR 1 (pre vs new 0.0065, noise 0.0071).
- `HE_GPU_DEBUG=1` D3D12 at 0.5 (TAA) and 1: only the known ClearRenderTargetView clear-value message (24x both).
- Exported game (FgWitness export copied to C:/hw356hb/game, exe + engine bundle from this tree), RenderScale 0.5 FXAA:
  D3D11 and D3D12 log `swapchain post chain active (1600x900)` + `FSR 1 (EASU + RCAS) 800x450 -> 1600x900`, run 20 s, 0
  errors; D3D12 with the debug layer: clear-value message only.
- fxc check: all 131 embedded shaders compile; he_tests (scratch APPDATA): 6629 of 6630 pass, the one failure is the known
  GameBuildConfig fixture (test_game_build_config.cpp:156, fixed on the topic branch 017051043).

**Not verified:** D3D11 debug layer (`HE_GPU_DEBUG` does nothing on D3D11, pre-existing); SSAO at 0.5 (no witness scene);
a picture of the exported game (log only); performance (not measured, GPU shared); a FSR 3.1 <-> FXAA switch at one scale
in a running editor (code path `fsr1LayoutStale`, not driven).

**Decisions:** ID3DInclude as the contract says, so the two FSR 1 compiles bypass the D3D bytecode cache (~55 + 10 ms per
start, logged as `[startup] D3DCompile fsr1/main`). EASU constants with input = texture = scene size (dedicated targets, no
sub-rect). FSR 1 needs both shaders: without them render scale needs a temporal upscaler (D3D12) / does not exist (D3D11).

**Next steps:** (1) main session: editor slider gating (EditorSettingsPanel.cpp:483 allows scale only for FSR/DLSS — now any
AA on D3D11/D3D12; tooltip text); (2) PlayerSettings.cpp:327 `upscalerModes`: D3D11 now reports render scale, but DLSS
there is DLAA, so with DLSS the modes should stay NativeAA on D3D11; (3) release note: a RenderScale < 1 saved on
D3D11/D3D12 without a temporal upscaler now renders below the display size.
