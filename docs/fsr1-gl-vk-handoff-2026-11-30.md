# FSR 1 + render scale on OpenGL and Vulkan (topic 356, 30.11.2026; contract: upscalers plan doc, "FSR 1 and render scale")
## Handoff

- **Topic / step:** 356, FSR 1 on GL + Vulkan (D3D11/D3D12 run in a sibling worktree, Metal is Mac work)
- **Branch / commit:** `local/356-glsl` @ 386c4be5b (Vulkan), a6cf33852 (OpenGL), this doc after them (pushed: no)
- **Done:** render scale < 1 works on Vulkan without a temporal upscaler (Off/FXAA/SMAA/TAA or a fallen-back
  FSR/DLSS/XeSS) and on OpenGL at all: scene + tail at the render size, EASU to the display size, RCAS (AA Sharpness),
  UI after. Editor viewport and game swapchain both. Scale 1 (and > 1) = same calls as before, no extra pass.
- **Files touched:**
  - `VulkanRenderer.h:1279` sceneSizeFor (FSR 1 scales too), `:1288` frameMipBias (FSR 1: log2(r/d), no -1),
    `:1295` FSR 1 members (`m_fsr1Tail`, `m_tailW/H`, `fsr1For`), `:1349` tailHdrImage keeps m_hdrImage in FSR 1 frames.
  - `VulkanRenderer.cpp:656/695` rebuild when FSR 1 <-> temporal at the same scale; `:7910` decided with the viewport
    set; `:6770` tail targets at the tail size + `m_fsr1In/Easu` + FBs + sets; `:1435` tail uses tW/tH;
    `:1662` EASU + RCAS passes + log; `:6592` pipelines (push constants, 64 B); `:1898` caps; `:9236/9298` still set.
  - `shaders/fsr1_easu.frag`, `fsr1_rcas.frag`; `src/HE_Rendering/CMakeLists.txt` (glslc -I vendor, he_fsr1 links).
  - `OpenGLRenderer.cpp:1346` shim + strings, `:1386` fsr1Source, `:5121` CreateFsr1Pipeline, `:5173` targets,
    `:15523/15535` Render() sizes both paths, `:13127` DrawScene display size, `:13639` EASU + RCAS + UI at display,
    `:14086` graph-material mip bias, `:15959` caps. `scripts/validate_embedded_shaders.py:90/337/454` FSR 1 splice.
- **Verified** (NN-WS03 RTX 4070, Release tree `C:/hw356gb`, hidden editor dumps, SHADOWINSTTEST scene, 1280x720,
  pre = build of 14d389b6a in `C:/hw356gb/pre`):
  - Scale 1: GL pre vs post **0 differing pixels** (and post vs post 0). Vulkan: rows 50-100% identical (0.0000), the
    sky band within run-to-run noise (pre-post 0.53, post-post 1.03; animated clouds). No FSR 1 line in either log.
  - Scale 0.5, both: log `FSR 1 (EASU + RCAS) 640x360 -> 1280x720`; quadrant means = 1.0's (GL 208.1/196.6/191.1/187.6
    vs 208.3/196.7/191.1/187.6); not flipped (diff vs 1.0 frame 0.47 / vs flipped 22.8 GL, 0.58 / 22.7 VK).
  - EASU vs bilinear stretch (`HE_FSR1_BILINEAR=1`) in the cube band (rows 36-50%): edge p99 gradient GL 33.5 vs 27.4,
    VK 41.0 vs 33.5 (1.0 frame 40.9 / 52.3); diff to the 1.0 frame GL 0.73 vs 0.90, VK 0.86 vs 1.08.
  - RCAS: AA Sharpness 0 vs 1 (scratch config) differ 1.12 (GL) / 1.18 (VK); band gradient 1.40 -> 2.61 / 1.73 -> 2.87.
  - Off, SMAA and TAA at 0.5 run FSR 1 (VK log `TAA resolve active (640x360)`). Motion blur at 0.5
    (`HE_DUMP_MOTIONBLUR=1`, `MBYAWSTEP=0.3`) acts as at 1.0: cube band on vs off 0.16 vs 0.15 (VK), 0.12 vs 0.11 (GL).
    Vulkan `HE_GPU_DEBUG=1` at 1.0, 0.5 FXAA / TAA / SMAA / motion blur: validation enabled, 0 [ERROR]. Mip bias (`HE_DUMP_MIPTEST`, 0.5): VK floor bias on vs `HE_FSR_MIPBIAS=0`
    differ 1.46 (gradient 10.8 vs 8.9); GL 0.00 (built-in material, see Pending).
  - FSR 3.1 / DLSS / XeSS at 0.5 on Vulkan: own lines unchanged (`FSR 3.1.6 active (640x360 -> 1280x720 ...)`,
    `DLSS 310.9.16 Performance (640x360 -> 1280x720)`, `XeSS 2.0.2 Performance`), no FSR 1 line; images vs pre
    0.03 / 0.08 / 0.01 below the sky.
  - Exported game (copy of `C:/hwfg/outvk356` with this build's `deploy/Game/HorizonEngine`, AA FXAA, 0.5, hidden):
    Vulkan `FSR 1 ... 800x450 -> 1600x900`, `HE_GPU_DEBUG=1` 0 errors, alive after 25 s; OpenGL same line,
    `HE_GL_DEBUG=1`: no HIGH / error-type messages, glGetError 0.
  - Build-time shader validation: 131 compile incl. kFsr1EasuFS/kFsr1RcasFS (GLSL 4.10 + shim); negative control
    (shim's packHalf2x16 define removed) fails both. glslc compiles fsr1_*.frag.
  - he_tests (Release, scratch APPDATA): 6628 / 6629 passed; the 1 = `GameBuildConfig: the generator writes the
    checked-in fixture header` (test_game_build_config.cpp:156) — HE_Core + fixture, untouched by this branch's diff.
- **Not verified:** switching FSR 3.1 <-> FXAA at the same scale at runtime (dumps set the mode once; the rebuild
  path is code-read only); a still / RVT page taken while FSR 1 runs; GL on macOS 4.1 (only glslangValidator 4.10);
  the graph-material mip bias on GL (wired, no textured graph witness run); performance (shared GPU).
- **Decisions taken:** push constants instead of the spike's UBO (no per-frame buffer racing frames in flight);
  EASU/RCAS through the AA pass's render pass + a colour-write -> shader-read memory barrier; GL decides the render
  size in Render() and passes the display size into DrawScene (stills/RVT/RenderWindow stay native); camera aspect and
  UI layout stay the display's; RGBA8 intermediates; `HE_FSR1_BILINEAR=1` as the witness control on both.
- **Pending:** GL built-in scene shader (kUnlitFS) albedo has no mip-bias slot (graph materials have it). Vulkan's
  `.spv` reach the deploy only through HorizonEditor's POST_BUILD (no HeDeployShaders on this branch).
- **Traps:** a scratch config must be `{"CustomConfig":[{"Key":"AASharpness","Value":0}]}` — a bare top-level key is
  ignored (the first sharpness A/B came out identical for that reason). `py` loses numpy in a call where APPDATA
  was redirected. Vulkan dumps differ run to run in the sky band only.
- **Next steps:** 1. Main session: EditorSettingsPanel.cpp:483 `scaleOK` still needs Metal or AA 5/6 (XeSS 7 missing
  too) — FSR 1's modes (Off/FXAA/SMAA/TAA) cannot reach the slider; make it `scaleCap`, fix :477-481 (> 1 is no
  supersampling, "only through an upscaler") and the tooltip :488-491; PlayerSettings.cpp:326 offers no scale modes
  without a temporal upscaler (project RenderScale still applies); plan-doc item 11 "OpenGL has no render scale" is
  stale; release note. 2. Merge with the D3D worktree's branch. 3. GL built-in albedo bias if wanted.

## Step 6 (Vulkan): static velocity from the depth (D3D12's 8918dac59)

- **Done:** before the objects' velocity pass a fullscreen pass (`taa_static_velocity.frag`, own render pass
  `m_taaStaticVelRP`, depth sampled SHADER_READ_ONLY through the fog's set) writes the camera's own motion for every
  pixel the depth holds: now = viewProjJit·inv(viewProjJit), prev = prevJitHere·inv(viewProjJit), in double
  (motionBlurReproject); the objects' pass then opens as `m_taaVelocityLoadRP` (colour LOAD, compatible) and skips
  foliage clusters and objects whose transform equals last frame's or is first seen. Skinned + landscape still draw.
  `HE_TAA_STATICVEL=0` = old draws. Vulkan now has `HE_TAA_VELOCITY_STATS` / `_PGM` / `_RAW` (velocity image got
  TRANSFER_SRC). Code: VulkanRenderer.h:1417, .cpp:7471 (passes/pipeline), :7839-7942 (encodeTaaVelocity), :8001/:8049.
- **Verified** (editor dumps, SHADOWINSTTEST, SKYTEST CAMY 3 CAMZ 9 PITCH -12, TAA, 40 frames, MB off, raw diff
  `sv\veldiff.py`): slide PANMOVE 0.05 — 312665 moving px both ways, max diff 0.0024 px, rms 0.00043; yaw PANYAW 0.4 —
  312368 px, max 0.0051 px, rms 0.00050 (D3D12: 312970, 0.0024 / 0.0051). `HE_GPU_DEBUG=1` slide on/off and yaw on: 0
  errors. FSR 3.1 (AA 5) and FSR 1 (TAA, 0.5) dumps: own log lines, velocity on vs off max 0.0012 px, FSR 1 image
  identical below the sky, FSR 3.1 0.026 (its run noise). Captures in `C:/hw356gb/sv`.
- **Not verified:** the cut-out case itself — `HE_DUMP_FOLIAGETEST` draws nothing on this branch (legacy terrain), so
  an alpha-cut plant over ground was never in a frame; a moving (non-skinned) object's own velocity over the static
  field (the witness scene's cubes stand still).
