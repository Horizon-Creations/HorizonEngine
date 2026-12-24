# Upscalers: FSR, DLSS, XeSS (plan, 27.11.2026)

Owner's request (27.11.): integrate FSR, then DLSS and XeSS natively (super resolution first; frame generation
later). Branch `claude/upscalers-fsr`, on top of `claude/motion-blur-d3d-vulkan` (both rebuild the post chain).

## What the engine has (survey, file:line on that branch)

- `AntiAliasingSettings::renderScale` (IRenderer.h:483) is read by **Metal only** (MetalRenderer.mm:13790,
  sizes :19839-19844). Metal's order is the template: scene, velocity, DoF, fog, motion blur, bloom at render
  size → MetalFX on the HDR image before tonemap (:20328) → tonemap, TAA, AA, UI at output size.
  MetalFX gets color (HDR), depth, velocity (`motionVectorScale = -w,-h`: velocity is uvNow-uvPrev), jitter
  `-m_taaJitter`, reset on recreate; no exposure.
- D3D12 / Vulkan: everything at viewport size; TAA resolves on the tonemapped RGBA8 image (D3D12 :2875,
  Vulkan :1290); jitter = `HE::taaJitter` Halton(2,3) 8 phases in pixels (TemporalAA.h:20).
- Velocity RG16F uvNow-uvPrev (D3D12 HlslSources.h:751, Vulkan taa_velocity.frag:17), written for the tile
  ground, non-skinned objects, foliage; **not** for skinned meshes, particles, the transparent tail, sky (0).
- Exposure: a fixed 1.0 (no auto exposure). No texture mip bias tied to render scale anywhere.
- Third-party binaries: precedent = Steam Audio, `file(DOWNLOAD … EXPECTED_HASH SHA256)` at configure and a
  POST_BUILD copy next to the editor (CMakeLists.txt:742-800, src/HE_Scene/CMakeLists.txt:208-219).

## The SDKs (checked 27.11.)

| | APIs (SR) | GPUs | How it ships | License |
|---|---|---|---|---|
| AMD FSR SDK v2.4.0 (28.10.2026; FSR 3.1.x + FSR 4 behind one API) | D3D12, Vulkan 1.2 (parity since 2.4) | 3.1: any SM 6.2; 4: Radeon RX 9000+ | signed DLLs in the repo `Kits/FidelityFX/signedbin`: `amd_fidelityfx_loader_{dx12,vk}.dll` (39 KB) + `amd_fidelityfx_upscaler_dx12.dll` (57.7 MB) / `_vk.dll` (36.1 MB); headers `Kits/FidelityFX/api/include` + `upscalers/include/ffx_upscale.h` | binary redistribution free, notices required, no reverse engineering |
| NVIDIA DLSS SR 4.5 via Streamline | D3D12, Vulkan (D3D11 via NGX) | RTX | Streamline (open source) + DLSS DLLs | NVIDIA SDK terms |
| Intel XeSS 2.x SR | D3D12, Vulkan, D3D11 (`libxess_dx11.dll`) | any SM 6.4 (DP4a), best on Arc | prebuilt DLLs, github.com/intel/xess | Intel license, binary only |

## Steps

1. **Upscaler slot + render scale on D3D12 and Vulkan** (no SDK yet). Scene, velocity, fog, motion blur at
   render size; an upscale step on the HDR image before bloom/tonemap (Metal's order); bloom, tonemap, AA, UI at
   output size. Without an upscaler the AA resolve stretches bilinearly (Metal's fallback). `AAMethod` gets
   `FSR = 5` (later DLSS/XeSS), `ResolveAAMethod` falls back FSR → TAA, `Capabilities::supportsFSR`.
   Texture mip bias `log2(renderScale)` on material samplers while upscaling. Witness: scale 1.0 byte-identical
   to today; 0.5 renders a quarter of the pixels.
2. **FSR on D3D12 and Vulkan** through the loader DLLs (`ffxCreateContext` / `ffxDispatch`, upscale context per
   size and quality): HDR color, depth (GL ndc z 0..1, not inverted), velocity with scale `(-w, -h)` like
   MetalFX, FSR's own jitter sequence (`ffxQuery` phase count / offset) instead of Halton-8 while it is on,
   pre-exposure 1 (or FSR's auto exposure), reset on resize, cut, quality change. DLLs fetched at configure with
   SHA256 (Steam Audio's pattern), copied next to the editor and into the exported game; the license notice
   into the export. Witness: FSR at 0.5 vs native vs TAA, still and in flight.
3. Velocity for skinned meshes and particles (or FSR's reactive mask for the transparent tail): without them
   they smear under any upscaler.
4. DLSS SR via Streamline (D3D12, Vulkan), same slot.
5. XeSS SR (D3D12, Vulkan, D3D11), same slot.
6. Editor: AA mode list + quality preset (Native AA / Quality 0.67 / Balanced 0.58 / Performance 0.5) in
   Preferences and the export; help entries.
7. Frame generation (FSR FG, DLSS FG, XeSS FG): game runtime only (the editor viewport is no swapchain),
   D3D12/Vulkan, swapchain ownership + HUD-less image; its own topic.

## FSR 1 and render scale on every Windows backend (steps 3 / 7 / 11, contract of 30.11.)

- **What it is:** FSR 1 (EASU + RCAS, `he_fsr1`, AMD's headers in `src/HE_Rendering/vendor/fidelityfx-fsr1`) is the
  implicit **spatial** upscaler for `AntiAliasingSettings::renderScale < 1` whenever the AA method is NOT a temporal
  upscaler (Off / FXAA / SMAA / TAA, or FSR / DLSS / XeSS that fell back). No new `AAMethod`, no new setting.
  `supportsFSR` stays FSR 3.1's (it gates FSR FG). `supportsRenderScale` becomes true on D3D11, D3D12, Vulkan, OpenGL.
- **Order (AMD's, the same on every backend):** scene, fog, motion blur, bloom, tonemap and the AA pass all at the
  render size (`IRenderer::UpscaleRenderSize`); then EASU (render → display size, LDR / perceptual input), then RCAS
  (display size, sharpness = `Fsr1::rcasStops(aaSharpness)`), then the UI at the display size. D3D12 / Vulkan keep their
  temporal upscalers' slot (HDR, before bloom) for FSR 3.1 / DLSS / XeSS; FSR 1 frames do not use that slot.
- **TAA with render scale** = TAA at the render size, then EASU. This is how step 3 closes; it is NOT temporal
  upsampling (TAAU). True TAAU stays the temporal upscalers' job.
- **Scale 1 (and > 1, which counts as 1)** = no extra pass, byte-identical to before. **Behaviour change:** a project
  whose RenderScale was < 1 on D3D11 / OpenGL / D3D12 or Vulkan without a temporal upscaler used to ignore it and now
  renders below the display size (release notes).
- **Mip bias** in FSR 1 frames: `log2(render / display)` (Intel's / AMD's FSR 1 guidance, no extra −1) where the
  backend has the slot (D3D12 / Vulkan: `UpscaleMipBias` path, `HE_TEX_BIAS`); D3D11 / OpenGL wire it if their material
  path reads `HE_TEX_BIAS`, else it is noted as open.
- **Shaders:** HLSL (D3D11 and D3D12 both compile with fxc ps_5_0 at runtime) gets the headers through an `ID3DInclude`
  that answers `Fsr1::headerText(name)`; OpenGL (#version 410) prepends the text, with a bit-exact `packHalf2x16` /
  `unpackHalf2x16` shim before it (GLSL 4.10 lacks them; ffx_a.h's GLSL helpers name them); Vulkan compiles
  `shaders/fsr1_easu.frag` / `fsr1_rcas.frag` at build time with `glslc -I vendor/fidelityfx-fsr1`. All four spike-compiled
  on 30.11. (fxc ps_5_0, glslangValidator 4.10 core + shim, glslc). Metal (30.11., Mac): the same GLSL with the headers
  spliced in, translated to MSL by he::shaderc at the first scaled frame; MetalFX (AA = MetalFX) keeps its own scalers.
  See "Handoff — Metal: FSR 1, mip bias, UI size" at the end.
- **Witness per backend:** scale 1.0 identical to before (no FSR 1 pass in the log); 0.5 logs
  `FSR 1 (EASU + RCAS) WxH -> WxH` and renders a quarter of the pixels; EASU keeps the cube band's edge gradient above a
  bilinear stretch of the same frame; RCAS answers AA Sharpness (0 vs 1 differ); debug layer / validation clean;
  an exported game runs at 0.5.

## Release notes text (0.8.0, upscaling and frame generation)

- **Upscaling:** choose AMD FSR 3.1 (FSR 4 on Radeon RX 9000, picked by AMD's runtime), NVIDIA DLSS / DLAA or Intel XeSS
  as the anti-aliasing on DirectX 12 and Vulkan (DLSS also on DirectX 11 as DLAA), MetalFX on the Mac. Render Scale and
  the Upscaler Quality presets (Native AA, Quality, Balanced, Performance, Ultra Performance) set the render size.
- **FSR 1 everywhere else:** with any other anti-aliasing a Render Scale below 1 now renders smaller and AMD FSR 1 scales
  and sharpens the image on DirectX 11, DirectX 12, Vulkan, OpenGL and Metal, with a texture mip bias that keeps the
  ground's detail. **Behaviour change:** projects whose Render Scale was below 1 on a backend that used to ignore it now
  render below the window size; on Metal the old plain stretch becomes FSR 1.
- **Frame generation** in exported games: FSR 2x, DLSS 2x (RTX 40) up to 4x / 6x on RTX 50 with **Dynamic** multi frame
  generation, XeSS 2x (DirectX 12), MetalFX 2x (macOS 26, VSync on: the game renders at half the display's rate); the UI
  stays sharp over generated frames.
- **Mac fixes:** the game's UI under a Render Scale below 1 is laid out for the window again (it sat in the top-left
  corner), and MetalFX frame generation reaches the full refresh rate (it showed 39 of 60 frames on a 60 Hz MacBook Air).
- **Low latency:** NVIDIA Reflex (Off / On / On + Boost) and AMD Anti-Lag 2 (Off / On), On by default where they run.
- **Sharper motion around foliage:** what stands still takes its motion vectors from the depth, so TAA and every upscaler
  stop smearing the ground behind alpha-cut leaves.
- Players switch all of it in a settings menu (`settings.*` rows; the game template's menu is wired), saved with
  `settings.save`. Licence notices for every SDK are exported beside the game.

## Handoff

- **Topic / step:** Hive topic 356 (branch `claude/upscaling-fsr-dlss-xess`; local branch `claude/upscalers-fsr` —
  push with `git push origin HEAD:claude/upscaling-fsr-dlss-xess`).
- **Done** (branch `claude/upscalers-fsr`):
  1. This plan; the SDK fetched at configure (`cmake/HeFidelityFX.cmake`, `7785dc13b`; owner allowed the download).
  2. FSR on **D3D12 as native AA** (render size = display size): `AAMethod::FSR = 5`, `Capabilities::supportsFSR`,
     `ResolveAAMethod` FSR → MetalFX/TAA; `D3D12Fsr.{h,cpp}` (loader by absolute path beside the exe, context with
     HDR + auto exposure, `HE_FSR_DEBUG=1` = the runtime's checks + its messages in the log, version logged);
     TAA's targets, jitter and velocity serve FSR (`taaWanted`), its resolve not (`aaTaa` = TAA only); FSR's
     jitter sequence (engine clip shift `(x, -y)`), dispatch after the fog and before motion blur (AMD's order —
     Metal runs MB before MetalFX), output copied back over `hdrRT`; real frames only (`mbRealFrame`); depth
     near plane = `2fn/(f+n)` (the depth is GL ndc z's kept half). Editor: "FSR" in the AA list, hint, help.
  3. **Availability in the UI** (`360d2b3fa`): `AAMethod::DLSS = 6`, `XeSS = 7` (no backend has them;
     fallback DLSS/XeSS → FSR → …); `Row::comboAvailable` greys an entry out with "(unavailable)" and a tooltip
     why; the capability list shows FSR/DLSS/XeSS/render scale/frame generation.
  4. **HorizonCode** (`7d9f51b09`): eleven `settings.*` rows (PlayerSettings.cpp:286-400, EngineApi.cpp:7198):
     `upscalers`, `isUpscalerAvailable`, `set/upscaler`, `upscalerModes` (NativeAA … UltraPerformance, the
     ratios of `ffx_upscale.h`), `set/upscalerMode`, `frameGenerationModes` (ints > 1), `isFrameGenerationAvailable`,
     `set/frameGeneration` (1 = off). Lists from `Host::graphicsSupport` (renderer caps at call time); a setter
     given what the machine cannot run warns and keeps the old value; saved with `settings.save`. The game's
     per-frame AA push lays the choice over the config (`settings::aaMethodFor` / `renderScaleFor`,
     GameApplication.cpp:3708); the editor's Play only records it (like VSync). New caps `supportsRenderScale`,
     `maxFrameGeneration` (IRenderer.h:348). `registry.json` NOT regenerated (its dump script is macOS-only).
  5. **Render scale / upscaling with FSR on D3D12**: `sceneW/H` (D3D12Renderer.cpp:1992, `IRenderer::UpscaleRenderSize`,
     clamp [1/4, 1]) sizes depth, `hdrRT`, TAA/velocity and every DrawScene pass; `fsrOut` (display size, made in
     `createPostFXResources`, slot 1) is what the tail reads (motion blur via `tailHdr()`, bloom, tonemap, AA, UI);
     caustics/fog draw at the scene size; FSR runs in every upscaled frame (unjittered + reset outside `taaFrame`).
     Context sized render → display (recreated on a scale change). Stills (RVT) stay unscaled; `rvtStillLeave`
     restores the scene size. `supportsRenderScale = supportsFSR` on D3D12; the Preferences slider needs FSR there.
     The FSR loader is found beside the module (`GetModuleHandleEx`), not the exe: the game keeps the engine in
     `HorizonEngine/`, where FSR never loaded before.
  6. **Frame generation, FSR 3.1 FG on D3D12** (game swapchain only, needs FSR as the AA method): own CMake files +
     `HE_HAVE_FSR_FG` (`amd_fidelityfx_framegeneration_dx12.dll`, 30 MB, signed by AMD, SHA256-pinned).
     `D3D12Fsr::replaceSwapchain` — AMD sample's pattern, NOT Wrap: the hwnd's swapchain is released and the
     swapchain context makes the proxy `ForHwnd` (first FG frame, once per run, never back); FG context at the back
     buffer size (recreated after `ResizeBuffers`); per frame `ffxConfigure` (frameID +1, `frameGenerationCallback`
     dispatches inside Present, HUD-less = `viewportRT` copied before the UI pass) + `PrepareV2` on the upscaler's
     depth/velocity/jitter; teardown FG off → FG ctx → swapchain ctx → swapchain. `IRenderer::SetFrameGeneration`,
     `maxFrameGeneration = 2` when the provider answers; `settings.frameGenerationModes` is empty unless the
     upscaler is FSR. Game push per frame; `HE_GAME_FRAMEGEN=n` forces it, `HE_FSR_FG_STATS=1` logs generated /
     rendered, `HE_FSR_FG_DEBUG=1` AMD's tear lines.
  7. **Reactive mask** (`714b08504`): particles, glass and water have no velocity. `hdrRT` copied right before the
     blended tail (`fsrOpaque`), FSR's GENERATEREACTIVEMASK right after it at the end of DrawScene (AMD sample's
     scale 1 / cutoff 0.2 / binary 0.9 / tonemap+threshold+max), handed to the upscale dispatch. Fog and the
     underwater passes come after it, so they stay out. Witness switches `HE_DUMP_GLASSCUBE=<opacity>`,
     `HE_FSR_REACTIVE_STATS=1`, `HE_FSR_REACTIVE_PGM=<file>`, `HE_FSR_DEBUGVIEW=1`.
  8. **Skinned velocity** (`d406c6cd0`): the velocity pass redraws what the skinned pass drew
     (`skinVelDraws`, its bones-ring address) with `VSVelocitySkinned` (HlslSources.h, skins exactly like
     VSMainSkinned) and last frame's palette per entity (`taaPrevSkins`, second ring `m_prevBonesCB`). TAA, FSR and
     FG all read it. Witness `HE_DUMP_SKINTEST=<deg/frame>` (two-joint column), `HE_TAA_VELOCITY_STATS=1` /
     `HE_TAA_VELOCITY_PGM`, control `HE_TAA_SKINVEL=0`.
  9. **Mip bias** (AMD: `log2(render/display) - 1`, `IRenderer::UpscaleMipBias`): `frameMipBias` in DrawScene (FSR
     frames only) → `uGIParams.w` (scene shader's albedo `SampleBias`, PSMain + GBufPS) and `lit.giParams.w` =
     `HE_TEX_BIAS` (kLightingPreamble) for graph materials: `MaterialGraph::texBias` adds it to fragment-stage
     `texture()` reads (not `vs`/`ds`, not UI), `texGradScale` scales the bombed reads' gradients by `exp2`. The
     generated header defaults `HE_TEX_BIAS` to 0, so every other backend is unchanged (giParams.w = 0 there).
     The 5 shipped auto-landscape materials regenerated (+128 bytes each; Mix via a temp dir, its arrays untouched)
     and `DisplacementDemo.hasset` (`mat_gen` into a temp dir; its text differs by the bias only). `Water.hasset`
     NOT taken: its bake also lacks two older generator changes (`vWorldPos + heLight.worldOrigin`, `heApplyFogT`)
     nobody regenerated — a pre-existing stale bake, worth its own `mat_gen` commit.
     **Pre-existing fix on the way:** D3D12's static albedo sampler `s2` had `MaxLOD = 0` (zero-initialised desc),
     so simple textured materials never left mip 0 — they shimmered at a distance. Now `D3D12_FLOAT32_MAX`.
     Witness `HE_DUMP_MIPTEST=1` (1024² one-texel checker floor with its mip chain), control `HE_FSR_MIPBIAS=0`.
  10. **Vulkan, every FSR feature** (`2979f90ef`, `f1dfc0076`, FG commit after them): `VulkanFsr.{h,cpp}` (loader
     beside the module; `ffxQueryDescGetVersions.device` = `&VkDeviceContext`, a handle crashes in vulkan-1.dll),
     `encodeFsr` (VulkanRenderer.cpp) after the fog, before motion blur. Vulkan conventions: jitter `(x, +y)` as FFX
     gives it, near/far = `B/(A∓1)` (kVulkanClipFix), MV scale `(-renderW, -renderH)`. Device: `shaderInt16`,
     `VK_KHR_compute_shader_derivatives`, storage images without format, timeline semaphores (FG). Render scale:
     `m_sceneW/H` for every scene target, `m_fsrOutImage` read by the tail (`tailHdrImage`). Mip bias in Frame
     `giParams.w` (scene.frag, gbuffer.frag) + `HE_TEX_BIAS`. Skinned velocity `taa_velocity_skinned.vert` (prev bones
     ring). **Reactive mask: our own `fsr_reactive.comp`, not FFX's GENERATEREACTIVEMASK** — its Vulkan backend
     destroys that dispatch's image views while earlier frames still use them (VUID-vkDestroyImageView-01026, gone
     only with a device wait per frame); same math and AMD values, mask byte-identical to FFX's.
     **FG**: own CMake files after D3D12's (`HE_HAVE_FSR_FG_VK`, `amd_fidelityfx_framegeneration_vk.dll` 37 MB, signed
     by AMD, SHA256-pinned). The proxy needs queues of its own (createDevice: present = graphics family slot 1, async
     compute, image acquire; none free = no FG). `createSwapchain` makes the proxy when `m_fgProxyWanted` (first FG
     frame → `recreateSwapchain`; a resize makes it again), every acquire/present/get-images/destroy goes through
     `VulkanFsr`'s wrappers (FFX's replacement functions, plain Vulkan otherwise). **The proxy takes its back buffer
     in SHADER_READ_ONLY, not PRESENT_SRC** (barrier after the swapchain pass). Hudless = `m_viewportImage` copied before
     the UI pass (RGBA8, FG told so; the swapchain is BGRA8). Prepare/configure after DrawViewportFrame
     (`m_fgJitteredFrame`: DrawViewportFrame clears `m_taaFrame`). Teardown in `VulkanFsr::destroySwapchain`: FG off →
     FG ctx → WaitForPresents → swapchain ctx → `pOutDestroySwapchainFFXAPI`.
  11. **RVT page lookup takes the mip bias** (Hive step 4): `heRvtSample` (RvtLookup.h:84) picks its page mip as
     `floor(log2(metres per pixel / texel) + HE_TEX_BIAS)` — the pixel is a render pixel while FSR upscales, the page is
     chosen for the display one; a finer page that is not resident falls back to a coarser one (`eff`), never worse
     than before. `HE_TEX_BIAS` is 0 outside FSR frames, so every other backend and frame is unchanged (bias 0 = the old
     mip exactly). The 5 auto-landscape materials bake the lookup: regenerated (+596 bytes each = 2 lookups × the new
     lines; with the old lines put back only 6 container size bytes differ). New dump switch `HE_DUMP_RVTLIVE=1` (gone since the 30.11. merge of release/0.8.0: every dump now drives the RVT itself, `m_rvtLandscape`, unless an RVT witness switch is set; the recipes below work without it): the
     dump renders without scene ticks, so it drives an RvtLandscape around the dump camera itself (EditorApplication,
     before the last settle loop) — the RVT driver witnesses only use stills, which never upscale.
     Per backend (then; since item 25 D3D11 / OpenGL scale through FSR 1 with log2(r/d)): Software has no render scale. **Metal** upscales through MetalFX
     with no mip bias anywhere yet (scene albedo, graph materials, and its hand-kept MSL mirror of the lookup at
     MetalRenderer.mm:2986/3519) — Mac work, left open.
  12. **NVIDIA DLSS (Super Resolution + DLAA) through Streamline, D3D12 and Vulkan** (Hive step 15; owner 28.11.: Streamline
     now, not NGX directly — DLSS-G and Reflex need it later; download at configure; attribution in the About box).
     `cmake/HeStreamline.cmake`: release ZIP v2.14.16 (276 MB, SHA-pinned) once per build tree, only the needed files
     extracted and hash-checked (NVIDIA-signed sl.interposer / sl.common / sl.dlss / nvngx_dlss 310.9.16 /
     NvLowLatencyVk + licences), ZIP deleted. `he_streamline` (`StreamlineDlss.{h,cpp}`, shared by both backends,
     process-wide like Streamline): LoadLibrary after `sl::security::verifyEmbeddedSignature`, `slInit` with
     **manual hooking**, DLSS only, no OTA, `eUseDXGIFactoryProxy`, `eUseFrameBasedResourceTagging`; mode from the render
     scale (1 DLAA, 0.67 Quality, 0.58 Balanced, 0.5 Performance, 0.33 Ultra Performance); auto exposure; the DLSS
     functions come from `slGetFeatureFunction` only AFTER the device is set (before that: errors and a crash).
     The interposer is never unloaded (proxies are released after `slShutdown`).
     **Since 24.12.2026 the start runs beside the first frames** from the second start on: `docs/dlss-start-2026-12-24.md`;
     the order below holds for the first start on a machine, picture runs and D3D11.
     D3D12: Streamline on an NVIDIA adapter after the device; command queue and swapchain made through its proxies
     (device proxy, factory proxy — kept alive until after `slShutdown`), the renderer and FSR's FG use the NATIVE queue
     (`slGetNativeInterface`); FSR's FG swapchain is made from a native factory of its own. Vulkan: `slInit` before the
     instance + its instance extensions; on an NVIDIA device its device extensions and 1.2 features — then ONE
     `VkPhysicalDeviceVulkan12Features` carries timeline / BDA / descriptor indexing (the separate structs may not be
     next to it); `slSetVulkanInfo`; the plain swapchain calls and `vkDeviceWaitIdle` through its proxies
     (`VulkanFsr::SwapchainFns`); surface hooks not taken (SDL owns the surface). Both: DLSS takes FSR's place, inputs
     and output (`fsrOut`); render scale, TAA targets, Halton jitter and mip bias follow any upscaler (`upscalerFrame`).
     Signs: jitter = D3D12 (x, −y) / Vulkan (x, +y) of the engine's offset (FSR's convention), mvecScale (−1, −1).
  13. **NVIDIA DLSS Frame Generation (DLSS-G) + Reflex, D3D12** (Hive step 17): Streamline also loads `sl.dlss_g`,
     `sl.reflex`, `sl.pcl` (+ `nvngx_dlssg`, all SHA-pinned, NVIDIA-signed; `HE_DLSS_FG=0`: not). DLSS-G is unloaded
     right after init and loaded only while the game wants it (`fgWanted >= 2`, DLSS as the upscaler, swapchain post
     chain, not after FSR's FG replaced the swapchain); each switch makes the swapchain again through Streamline's
     factory proxy (`remakeSwapchainForDlssG`, NVIDIA's on/off pattern). A resize unloads it first (its options act only
     at the next Present; a mode-off right before `ResizeBuffers` gave "Repeated slDLSSGSetOptions" and FG never came
     back), the next frame loads it again. Per frame ONE token (`StreamlineDlss::beginFrame`, Render's start, with
     `slReflexSleep`): DLSS SR's constants, DLSS-G's tags (depth, velocity at render size, hudless = viewport RGBA8 copy
     before the UI, `eValidUntilPresent`, states at Present) and the PCL markers (simulation start/end at Render's start,
     render submit start after the frame wait / end after ExecuteCommandLists, present start/end around Present).
     Reflex low latency while DLSS-G is loaded, off otherwise (markers always). `Capabilities::maxFrameGenerationDLSS`
     (1 + `numFramesToGenerateMax`), `settings.frameGenerationModes` follows the upscaler (FSR's 2x / DLSS-G's max).
     `HE_DLSS_FG_STATS=1`: shown / rendered every 240 frames, per-interval 0/1/2/3+ histogram, occluded presents,
     foreground / visible.
  14. **Reflex as a player setting** (340f1a760): rows `settings.lowLatencyModes / isLowLatencyAvailable / setLowLatency /
     lowLatency` ("Off" / "On" / "OnBoost", prefs key `lowLatency`), `GraphicsSupport::reflex` from
     `Capabilities::supportsReflex`; the game pushes `IRenderer::SetLowLatencyMode(settings::lowLatencyModeFor())` every
     frame; `StreamlineDlss::setReflexMode` / `applyReflex` keep it at least On while DLSS-G is loaded. **Default On
     where Reflex runs** (was: on only with DLSS-G). **ABI:** `SetLowLatencyMode` sits mid-vtable in `IRenderer` — a game
     exe built before it crashes (0xC0000005) with a new DLL; copy exe AND DLL into a test export.
  15. **DLSS-G UI buffer, D3D12** (30ca093b1): the UI canvas drawn a second time on transparent black into `fgUi` (RGBA8,
     back-buffer size; the UI PSO's "over" blend leaves RGB premultiplied, alpha the coverage), tagged
     `kBufferTypeUIColorAndAlpha` beside hudless; then `enableUserInterfaceRecomposition` + fullscreen-menu detection.
     `HE_DLSS_FG_NOUI=1`: hudless only. **Vulkan likewise**: `m_fgUi` + `m_fgUiRP` (m_uiViewportRP with a clear from
     UNDEFINED — render-pass compatible, so `m_uiViewportPipeline` draws into it), `ensureFgUi` beside the hudless.
  16. **DLSS-G + Reflex on Vulkan** (2696d3400 device, aa800502c render path): Streamline loads all four features on
     Vulkan too; `vkRequirements(req, true)` merges them (RTX 4070: + `VK_NV_optical_flow`, `VK_NV_low_latency(2)`,
     external memory / semaphore (win32), `maintenance4`, 1.3 `synchronization2`, +1 graphics +2 compute queues).
     createDevice checks DLSS's set and the merged set apart — **DLSS stays when only DLSS-G's needs are missing**
     (`dropFrameGen`, the three features unloaded in `queryReflexAndFrameGen` before any swapchain). synchronization2 =
     `VK_KHR_synchronization2` + its feature struct (the device is 1.2); `VK_KHR_format_feature_flags2` added beside
     optical flow (its dependency, unlisted). Streamline's queues after the game's and FSR FG's in each family. Render:
     D3D12's flow (`recreateSwapchain(1/0)` = destroy, load/unload, create; any other remake unloads); token + markers
     + Reflex sleep per frame; depth (DEPTH_ATTACHMENT), velocity, hudless (SHADER_READ, now with a view) tagged.
     **Streamline's Vulkan traps:** the window's surface must come from its `vkCreateWin32SurfaceKHR` proxy ("Could not
     find a window corresponding to this application"), and that proxy crashes before `slSetVulkanInfo` — SDL's surface
     is replaced right after the device; the real swapchain images need TRANSFER_DST (it copies each shown frame in);
     **its own back buffers are handed over in TRANSFER_SRC**, not PRESENT_SRC (its pacer copies from them; barrier
     after the swapchain pass while DLSS-G is loaded, like FSR's proxy wants SHADER_READ).
  17. **DLSS on D3D11, native size (DLAA)** (Hive step 16): `StreamlineDlss::Api::D3D11` (`eD3D11`, DLSS alone — no
     DLSS-G/Reflex there). D3D11 has no device proxy: `slSetD3DDevice(native)`, then the swapchain from
     `D3D11CreateDeviceAndSwapChain` is upgraded to Streamline's proxy before `createRTV` (its present hook every frame);
     `slShutdown` before the swapchain goes. Render: TAA's jitter/velocity (`taaFrame` also for DLSS), dispatch on `hdrTex`
     after the fog, before motion blur (D3D12's place), `dlssOut` (RGBA16F + UAV) copied back; DLSS leaves CS state on the
     context — CS UAVs/SRVs/shader cleared after it; AA slot = blit. `supportsDLSS` on D3D11; no render scale there, so
     `settings.upscalerModes` = NativeAA. D3D11's samplers all set `MaxLOD` (the D3D12 `s2` bug is not there).
  18. **The template's settings menu gets the graphics rows** (Hive step 22; ProjectManager.cpp `settingsMenu*`): Upscaler,
     Upscaler quality, Low latency (combos) and Frame generation (check, on = 2x), beside the general options in a 4-column
     grid. Combo options cannot come from a graph (no StringList pin), so they are fixed labels and the graph holds the
     row names index for index (`UpscalerNames` / `UpscalerModeNames` / `LowLatencyNames` variables); a pick goes
     index → name → setter → `Refresh`, so what the machine cannot run snaps back. Frame generation / low latency are
     greyed out (`Enabled`) when not available. **Pre-existing fix:** both grids kept UIGrid's default 300 px height, so
     Reset and Back sat below the card (y 877 on a 720 canvas); grids are now as tall as their rows.
  19. **Editor: Upscaler Quality + Frame Generation** (Hive step 21; EditorSettingsPanel.cpp `row("aa")`): "Upscaler Quality"
     = presets of Render Scale (Native AA 1 … Ultra Performance 1/3, "Custom" between; slider floor now 0.33);
     "Frame Generation" Off/2x/3x/4x greyed by the AA's maximum (FSR's / DLSS-G's), stored as `EditorConfig::FrameGeneration`
     (config + export key `FrameGeneration`) = `settings::Host::frameGeneration`, the game's default until the player
     chooses (`settings::frameGeneration()` reads it when nothing is chosen). Catalog row + help entries.
     **Project Settings ▸ Graphics** (same rows, `HE_PROJECT_GRAPHICS_FIELDS`): `frameGeneration` added; **fix:**
     `antiAliasing` was clamped to 0..4, so a project owning its graphics silently shipped MetalFX instead of
     FSR/DLSS/XeSS (5..7) — now 0..7, round-trip test with DLSS.
  20. **Intel XeSS Super Resolution, D3D12** (Hive step 18; owner allowed the download 28.11.): `cmake/HeXess.cmake` (SDK
     3.0.2 ZIP 77 MB SHA-pinned, `libxess.dll` / `libxess_fg.dll` / `libxell.dll` Intel-signed + hash-pinned, Intel
     Simplified Software License as `INTEL_XESS_LICENSE.txt` beside editor and game; D3D11's `libxess_dx11.dll` not taken —
     Intel: D3D11 needs Arc). `he_xess` (`XessSr.{h,cpp}`, shared with Vulkan): LoadLibraryEx beside the module,
     GetProcAddress only; context after the device (any vendor with SM 6.4: the RTX 4070 runs Intel's DP4a path,
     "XeSS 2.0.2"); `ensure(display, scale)` initialises for the display size + quality (1 AA, 0.67 Quality, 0.59
     Balanced, 0.5 Performance, 0.33 Ultra Performance), the renderer waits for frames in flight before a re-init;
     auto exposure; low-res undilated velocity, `xessSetVelocityScale(-renderW, -renderH)` per frame. Its own jitter
     (`XessSr::jitter`: Halton 2,3 over ≥ 8·ratio² phases), clip shift like FSR's (y flipped), FSR's slot / `fsrOut`.
     Mip bias Intel's `log2(render/display)` (AMD's minus 1 left out). Switches `HE_XESS=0`, `HE_XESS_JITTERFLIP=x|y|b`,
     `HE_XESS_MVFLIP=1`.
     **Vulkan:** XeSS 3 wants a **Vulkan 1.3 instance** (taken where the loader has it — so every Windows Vulkan run with
     libxess.dll beside it now runs a 1.3 instance; `HE_XESS=0` keeps 1.2) + `VK_EXT_mutable_descriptor_type`; its
     features are patched into our chain the way Intel asks (`VkPhysicalDeviceFeatures2` head, `pEnabledFeatures` null).
     It appends `VkPhysicalDeviceVulkan13Features`: DLSS-G's separate synchronization2 struct is folded into it (VUID), and
     `privateData` is set where the device has it (XeSS makes private data slots without asking). A device that refuses
     XeSS's needs is made again without XeSS. Jitter as FSR's on Vulkan (as is), output in GENERAL, inputs SHADER_READ.
     `he_streamline` / `he_xess` now build on every platform (stubs without the SDKs): VulkanRenderer.h asks them inline.
  21. **Intel XeSS Frame Generation + XeLL, D3D12** (Hive step 19; `XessFg.{h,cpp}` in he_xess): libxess_fg.dll +
     libxell.dll beside the module; XeLL and XeSS-FG contexts after the device, connected (`SetLatencyReduction`); max from
     `xefgSwapChainGetProperties` (non-Intel: 1 generated = 2x). The first game frame that wants it (fgWanted ≥ 2, XeSS
     the upscaler, not on a swapchain FSR-FG / DLSS-G holds) replaces the swapchain by XeSS-FG's proxy
     (`InitFromSwapChainDesc` from a native factory, the old one released first; once per run, FSR's pattern; failure =
     plain swapchain again). **XeLL owns latency while the proxy is in place** (Intel: no other beside it):
     `StreamlineDlss::suspendLatency` turns Reflex off and stops its token / sleep / markers; XeLL sleeps at Render's start
     and marks simulation / render submit / present with one frame id = the tags' and `xefgSwapChainSetPresentId`'s.
     Tags `UNTIL_NEXT_PRESENT` in their Present states: depth + velocity (scene size), hudless + the UI alone (back-buffer
     size, DLSS-G's `fgHudless` / `fgUi`, drawn for XeSS-FG too); constants: the engine's view / projection memcpy'd
     (DirectXMath's row-vector layout = glm's memory), XeSS's jitter, MV scale (−sceneW, −sceneH); UI composition ON
     (mode AUTO from the tags; `HE_XESS_FG_UIINTERP=1` = Intel's default interpolation, A/B). `Capabilities::
     maxFrameGenerationXeSS`, `GraphicsSupport::maxFrameGenerationXeSS`, settings / Preferences follow XeSS. Shutdown:
     the proxy released, then `xefgSwapChainDestroy`, then XeLL. Switches `HE_XESS_FG=0`, `HE_XESS_FG_STATS=1` (DLSS-G's
     line format: fgstats.ps1 reads it).
  22. **FSR 4 (Hive step 10, 30.11., without an RDNA 4 GPU)**: SDK 2.4.0's `amd_fidelityfx_upscaler_{dx12,vk}.dll` already
     carry FSR **4.1.2** (FP8 model, plus `FSR4_Int8` / `FSR4_Int8_Navi2` classes) beside 3.1.6 and 2.3.4; the loader offers
     per device what that device runs and creates the newest by default. No FSR 4-specific API in 2.4.0's headers (same
     create / dispatch / jitter / reactive descs), so no new render path. `D3D12Fsr` / `VulkanFsr::ensureContext` now log
     the provider the context RUNS (`FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION`, was: the list's first entry) and the
     list offered (`FSR 3.1.6 active (800x450 -> 1600x900; offered: 3.1.6, 2.3.4)`). `HE_FSR_VERSION=<name prefix>`
     (`ffxOverrideVersion`, a `shortcut:`) forces one for A/Bs; unlisted or refused = the loader's choice with a warning.
  23. **DLSS multi frame generation (RTX 50)**: the path already turned the multiplier into `numFramesToGenerate`, with the
     maximum from `slDLSSGGetState` at init (`available (up to Nx)` in the log); what was missing: every range stopped at 4x.
     A second ask once DLSS-G is loaded was tried and dropped: a stored 3x+ above an init maximum reads back as off
     (`settings::frameGeneration`), so DLSS-G would never load to ask. Ranges 1..6 (SL 2.14.16 documents up to 6x = max 5): `kFrameGenMax` (PlayerSettings), Preferences
     combo Off..6x greyed by the GPU's max, catalog row, `EditorConfig` / game config clamps, `ProjectSettings.h`
     `frameGeneration`. Same combo now reads `maxFrameGeneration` for MetalFX too (Hive step 27, not run on a Mac).
  24. **Dynamic MFG** (c77ed60f6): `DLSSGMode::eDynamic` where `bIsDynamicMFGSupported` (init's `slDLSSGGetState`, logged
     "…, dynamic"); `numFramesToGenerate` = the chosen multiplier − 1 as the ceiling, `dynamicTargetFrameRate` 0 = the display's.
     `IRenderer::SetFrameGenerationDynamic` (plain storage, last member), `Capabilities::dynamicFrameGenerationDLSS`, rows
     `settings.isFrameGenerationDynamicAvailable / setFrameGenerationDynamic / frameGenerationDynamic` (DLSS only), config key
     `FrameGenerationDynamic` (Preferences checkbox, catalog, project graphics, export), `HE_GAME_FRAMEGEN_DYNAMIC=1`.
  25. **FSR 1 + render scale on D3D11 / D3D12 / Vulkan / OpenGL** (steps 3 / 7 / 11; contract section above; handoffs
     `docs/fsr1-d3d-handoff-2026-11-30.md`, `docs/fsr1-gl-vk-handoff-2026-11-30.md`): `he_fsr1` + vendored AMD headers;
     `supportsRenderScale` on all four; Preferences slider / `settings.upscalerModes` / `renderScaleFor` no longer need a
     temporal upscaler (7c06033b0). Metal keeps MetalFX spatial (FSR 1 on Metal open, Mac). D3D11's DLSS stays DLAA.
  26. **Step 6, velocity of what stands still from the depth** (D3D12 8918dac59, Vulkan 958bcd09f): a fullscreen pass gives
     every depth pixel the camera's own motion (same convention as the objects' pass), the object loop draws only what moved
     (clusters and standing objects left out) — alpha-cut foliage no longer paints the card's motion over the ground behind
     its holes. `HE_TAA_STATICVEL=0` = old draws; `HE_TAA_VELOCITY_RAW` (D3D12, Vulkan) dumps the signed field;
     `HE_DUMP_FOLIAGEMAT=masked` = checker-cut witness material. GPU weather: D3D12 / Vulkan run the CPU pool (tail draws,
     already in the reactive mask).
  27. **AMD Anti-Lag 2** (step 14; acb6c7731 SDK, 85593d818 module + settings, e14aee5f7 D3D, bb6907f53 Vulkan): `he_antilag2`
     (D3D11 / D3D12 SDK headers, Vulkan `VK_AMD_anti_lag`), its sleep at `IRenderer::LatencyInputPoint` (Application, right
     before `PollEvents`), on/off through `SetLowLatencyMode` (`settings.lowLatencyModes` = Off / On on AMD), D3D12 + FSR FG
     marks end of rendering + tags FFX's swapchain. Witness switches `HE_D3D_ADAPTER=amd`, `HE_VK_DEVICE=amd`.
     Reflex (owner's call 30.11., c8fa9df76): its frame token, slReflexSleep and PCL SimulationStart moved to the same
     LatencyInputPoint (StreamlineDlss::inputPoint); beginFrame keeps that token, or starts the frame where no input point
     ran (editor dumps). DLSS-G 2x status 0x0 on D3D12 / Vulkan after it; the latency gain itself not measured.
- **Verified (22/23, 30.11., RTX 4070, exported game copies `C:\hwfg\out356*`, background):** D3D12 and Vulkan offer
  `3.1.6, 2.3.4` (4.1.2 filtered out on NVIDIA), default 3.1.6; `HE_FSR_VERSION=4` / `=9` warn and run 3.1.6;
  `HE_FSR_VERSION=2.3` runs 2.3.4 on both (D3D12 with `HE_FSR_DEBUG=1 HE_GPU_DEBUG=1`: only the known clear-value hint),
  exit 0, 0 errors. DLSS-G with `HE_GAME_FRAMEGEN=4`: "available up to 2x", set 2x, status
  0x0, 0 "Repeated slDLSSGSetOptions", 0 errors, exit 0, D3D12 and Vulkan (1.00 shown: background, as known).
  `test_player_settings` (DLSS max 6 → modes 2..6, 7 refused, max 4 → 6x reads back off, 4x kept), help audit clean.
  **Not verified:** FSR 4 itself (RX 9000: which provider the loader picks, its image, its cost; whether INT8 runs on
  RDNA 2/3), 3x-6x DLSS-G (RTX 50), whether an RTX 50 already answers its max at init.
- **Verified (24-27, 30.11., NN-WS03):** dynamic MFG requested on the 4070 (no eDynamic) = fixed 2x, status 0x0, 0 errors,
  D3D12 + Vulkan. FSR 1: per backend scale 1.0 identical to before (GL 0 px, D3D 0 px below the sky, VK rows 50-100 %
  identical), 0.5 logs `FSR 1 (EASU + RCAS) 640x360 -> 1280x720`, whole frame, not flipped, EASU beats a bilinear stretch
  (edge p99 GL 33.5/27.4, VK 41.0/33.5; D3D gradient 2.599/2.508), RCAS sharpness 0 vs 1 differ, debug layer / validation
  clean, exported games at 0.5 on all four (numbers in the two handoffs); main session re-ran 0.5 on all four after merging.
  Step 6: SHADOWINSTTEST + TAA, sliding 0.05 / yawing 0.4 deg per frame, static on vs off: 312970 (D3D12) / 312665 (VK)
  moving px, signed fields differ max 0.0024 / 0.0051 px; validation / debug layer clean. Anti-Lag 2 on NN-WS03's AMD
  Radeon iGPU (RDNA 2, driver 32.0.21034.41): D3D12, D3D11 and Vulkan exported games log "available" + "on", D3D12 with FSR
  FG 2x (240/240), 0 errors, no Update failure. FSR's loader on that iGPU also offers only 3.1.6 / 2.3.4.
  **FSR 1 GPU time** (editor dump `HE_DUMP_GPUTIME=300,2560x1440`, SHADOWINSTTEST + GI, FXAA, 3 interleaved pairs, median
  ms 1.0 → 0.5): OpenGL 6.78 → 2.40 (−4.4 every pair), Vulkan 6.2 → 3.4-4.6 (−1.6…−2.8), D3D12 6.6 → 5.5-6.0 (−0.6…−1.1),
  D3D11 a flat ~30 ms both ways (no usable GPU time with GI on). Without GI D3D12 / D3D11 at 0.5 are bimodal: min 2.5 ms
  (= GL's scaled cost) but median 5.5-6.0 / p90 8.4 — a light scene on the 4070 (clocks), not judged; step 25 needs a
  GPU-bound scene (make-heavy-scene.ps1) to say more.
  **Not verified (24-27):** the alpha-cut foliage case in a picture (HE_DUMP_FOLIAGETEST draws nothing on this branch:
  legacy TerrainComponent); a moving object's own velocity over the static field; Anti-Lag's latency itself (AMD overlay /
  FLM in front); FSR 1 on macOS GL 4.1 (glslangValidator 4.10 only); performance of any of it.
- **Verified** (NN-WS03, RTX 4070, Release; `HE_DUMP` SHADOWINSTTEST, 40 settle frames, cube band): the loader
  picks **FSR 3.1.6**, `HE_FSR_DEBUG=1` reports nothing. Sign A/B against the AA-off frame of the same pose
  (run-to-run noise 0.040): still FSR 0.754 vs jitter-y flipped 0.855; pan (`HE_DUMP_PANYAW=0.5`) FSR 1.239 vs
  motion vectors flipped 1.841 (visible ghost). FSR keeps the edge gradient (2.41 vs 2.39 off). Loader DLL
  renamed: one log line, TAA runs instead.
  Render scale 0.5 (log `FSR 3.1.6 active (640x360 -> 1280x720)`): whole frame (quadrant means = 1.0's), still
  1.35 vs off (1.0: 0.75; softer, no mip bias). Pan at 0.5: 1.35 vs motion-vector scale at display size 1.98 and
  sign flipped 2.18 (FSR run-to-run noise in a pan 0.045; an earlier "0.3-0.7" was a run that inherited a test
  switch, see the trap below). TAA at 0.5 = TAA at 1.0 (0.004: D3D12 does not
  scale without FSR). `HE_DUMP_GPUTIME=300,2560x1440`, 3 interleaved pairs: GPU median 9.96/8.89/8.82 ms at 1.0
  vs 3.74/3.90/4.44 ms at 0.5 (paired −6.2/−5.0/−4.4 ms); that run also resized the upscaled viewport (1280x720 →
  2560x1440 → back, `createViewportRT`). Motion blur + bloom at 0.5 with `HE_GPU_DEBUG=1` (+ `HE_FSR_DEBUG=1`):
  no debug-layer error (only the ClearRenderTargetView clear-value hint), MB acts (yaw-step horizontal gradient
  ×0.68). he_tests: full suite 6618/6621 (the 3 = gamepad tests, a real pad is attached), help audit.
  **Game** (export of a witness project via `ProjectExporter` from a throwaway test, D3D12, AA 5, scale 0.5, 1600x900):
  log `FSR 3.1.6 active (800x450 -> 1600x900)`, `frame interpolation swapchain in place`; `HE_GAME_FRAMEGEN=2`:
  `2640 generated / 2640 rendered = 1.00` (and on); FG off: `0 generated / 13920 rendered`. FG + `HE_GPU_DEBUG=1`
  + `HE_FSR_DEBUG=1`: no error. PrintWindow FG vs no FG: 0.097 mean diff (clouds only). Earlier run counted DXGI
  PresentCount ≈ 2.0 too (unreliable in a window: stalls; hence the callback counter).
  Reactive mask at 0.5: a 0.9 glass cube marks 1.92 % of the frame, exactly the cube (PGM); with volumetric fog the
  fog stays unmarked; a 0.4 glass over white stays under AMD's threshold (1 px), as designed; no tail = no mask;
  debug layer clean. Skinned velocity, 3°/frame, static camera: FSR 0.5 ~700 px moving (mean 1.16 px) only on the
  bending half (PGM), TAA 1.0 ~2900 px (mean 2.26 px); `HE_TAA_SKINVEL=0` 0 px; debug layer clean. Mip bias,
  checker floor far band (luma std): 0.5 without bias 0.81 → with 3.94 (repeat 3.93), 1.0 7.42 → 8.65; near/mid
  unchanged (mip 0 there); a forced +4 blurs it to 0 (the chain works); `test_material_graph` "Texture reads carry
  the upscaler's mip bias" (HLSL `SampleBias(..., heLight_giParams.w)`, `exp2` on the bombed gradients), the
  pinned-text test now proves the bias is the only change.
  **Vulkan** (same machine, FSR 3.1.6): still at 1.0 FSR 0.773 vs jitter-y flipped 0.823 (noise 0.049), at 0.5 1.36
  vs 1.63; pan MV flipped 1.153 vs 0.886; 0.5 = whole frame, log `640x360 -> 1280x720`; GPU 2560x1440 ~2.5-5 ms at
  0.5 vs ~6.2 ms at 1.0 (Vulkan clock drift, bimodal). Mip bias far band std 0.5: 0.90 → 3.95. Skinned velocity: TAA
  0.562 vs 0.689 without. Reactive mask at 0.5 with a 0.9 glass cube: 4284-4336 px (1.86 %, D3D12 1.92 %), PGM = the
  cube, byte-identical to FFX's mask; `HE_FSR_REACTIVE=0`, TAA, no tail: no mask; `HE_GPU_DEBUG=1` + fog: 0 errors.
  FG (Vulkan game export, 1600x900, scale 0.5): `FSR frame generation swapchain in place`, `6720 generated / 6720
  rendered = 1.00; proxy presents 13410` (FFX's own counter, ≈ 2×); `HE_GAME_FRAMEGEN=1`: 0 generated, no proxy; a
  window resize mid-run made the proxy again (1357x766) and FG went on at 1.00; WM_CLOSE: exit code 0. Validation with
  FG: only FFX-side messages left (`rw_output` 3-component write to BGRA, a static line width in one of its pipelines,
  2 "AMD FSR FrameRenderedSemaphore" per proxy + one pipeline set not destroyed at exit — teardown calls return OK);
  without FG 0. PrintWindow FG on/off: clean picture (the witness camera moves between runs, no pixel A/B).
  **RVT mip bias** (`HE_DUMP_AUTOLAND=1 HE_DUMP_AUTOLANDSIZE=512 HE_RVT=1 HE_RVT_NATIVE_NEAR=0 HE_DUMP_RVTLIVE=1`, camera
  (-150, 306, 200) pitch -6, FSR): RVT debug view, page mip of the ground pixels — 0.5 without bias 75.0 % mip 0 /
  14.6 % mip 1 / 10.4 % coarser, with 94.5 / 4.8 / 0.7 %, native 1.0 93.4 / 5.8 / 0.8 %; D3D12 and Vulkan identical.
  Lit, mean |luma gradient| far / mid band: 0.706 / 0.531 without, 0.955 / 0.668 with (repeats within 0.003 D3D12,
  0.024 Vulkan), 1.0 1.158 / 0.824; near band unchanged (mip 0 either way). `test_rvt_shader` pins the biased line.
  **DLSS** (DLSS 310.9.16, `Performance (640x360 -> 1280x720)`): sign A/B vs the AA-off frame, D3D12 / Vulkan — DLAA still
  0.643 / 0.644 vs jitter-y flipped 0.749 / 0.749, pan 0.844 / 0.849 vs motion vectors flipped 1.151 / 1.062 (noise ≤
  0.004); at 0.5 the pan still separates (0.87 vs 0.99, noise 0.1), the still does not (1.06 vs 1.06). Starts: an early
  D3D12 build crashed in sl.interposer in ~30 % (temporary device proxy released + patched factory v-table); after the
  fix 30/30 and 20/20 clean. FSR FG with Streamline loaded crashed in D3D12Core until the native queue went to FFX;
  then 7440/7440 = 1.00 (D3D12) and 2160/2160 = 1.00 (Vulkan). Game exports: DLSS 800x450 -> 1600x900 on both, exit 0.
  D3D12 debug layer: 0 errors. Vulkan validation: 2 messages on NGX's own image (`nv.ngx.dlss.resource`, first use).
  GPU 2560x1440 D3D12, 3 pairs: DLAA 6.6/7.7/6.7 ms vs Performance 6.2/5.6/5.5 (a light scene).
  **DLSS-G** (exported D3D12 game, DLSS Performance 800x450 -> 1600x900, `HE_GAME_FRAMEGEN=2`): Streamline reports DLSS-G
  available up to 2x (RTX 4070: no multi frame), status 0x0 throughout, the swapchain made again with it loaded,
  resources allocated, PCL / Reflex accepted. **Run 1: from frame 1795 on exactly 2x** (+480 shown per +240 rendered,
  steady to the end, ~250 rendered fps paced by Reflex), before that 1x. **Runs 2 and 3: 1x for the whole run** (every
  frame presented once, ~560 fps, no pacer), with the window visible, NOT foreground, never occluded (Streamline's
  verbose log names no reason; it toggles "fullscreen iFlip 1 -> 0" after ~7 s). Working hypothesis: DLSS-G only
  interpolates for the foreground window — **confirmed** by one focused 20 s run the owner allowed (28.11.): 2x
  (240/240 x2 per interval, foreground 1). Resize (run 3): unload, resize, load again, 2x set again, exit 0. FG 1:
  DLSS-G never loaded, exit 0.
  **Reflex default On** (D3D12 export, FSR FG): `Reflex low latency on`, FSR FG still 7200/7200 = 1.00, exit 0.
  `test_player_settings` covers the rows (no modes without Reflex, default On, unknown refused, OnBoost = 2).
  **UI buffer** (D3D12 export, DLSS-G 2x set): `DLSS Frame Generation 2x (UI recomposition)`, status 0x0, exit 0; debug
  layer: no error (only the known clear-value hint). The witness scene has NO widget: the UI buffer stayed transparent
  — tag and options accepted, UI content and recomposition quality not exercised.
  **Vulkan DLSS-G** (exported Vulkan game, DLSS Performance 800x450 -> 1600x900, background window): available up to
  2x, loaded, swapchain made again, 2x set, status 0x0, 1.00 (background, as D3D12); resize at 9 s: unloaded,
  1357x766, loaded, 2x, one "Repeated slDLSSGSetOptions" on that frame, exit 0. Validation: only messages on
  Streamline's own objects (pacer expects its `fake-swapchain-buffer` in TRANSFER_SRC but finds PRESENT_SRC; a
  present-semaphore reuse note). Regressions: Vulkan DLSS without FG, Vulkan FSR FG + Streamline (6000/6000 = 1.00),
  D3D12 DLSS-G, Vulkan editor dump (DLAA) — unchanged, exit 0. With the UI buffer and the TRANSFER_SRC hand-over the
  pacer message is gone; left: one Streamline-internal present-semaphore note (5×). `DLSS Frame Generation 2x (UI
  recomposition)` on Vulkan too.
  **Measurement, window in front** (owner's OK 28.11.; `scripts/dlssg-witness/rungamefocus.ps1` on the exports in
  `C:\hwfg\out` / `outvk`, foreground sampled 2/s: 39-40 of
  39-40 samples in front; `fgstats.ps1` = median over 240-frame intervals, first two left out; DLSS Performance
  800x450 -> 1600x900, light witness scene, vsync off, Reflex On):

  | API | DLSS-G | rendered fps | shown fps | shown / rendered | DLSS-G histogram |
  |---|---|---|---|---|---|
  | Vulkan | off | 628 | 628 | 1.00 | — |
  | Vulkan | 2x | 258 | 516 | **2.00** | 240 × x2 per interval, status 0x0 |
  | D3D12 | off | 805 | 805 | 1.00 | — |
  | D3D12 | 2x | 290 | 580 | **2.00** | 240 × x2, status 0x0, foreground 1 |

  Exit 0 everywhere, 0 errors. At these frame rates shown fps with FG stay below the FG-off fps: DLSS-G + Reflex
  pace the rendered frames.
  **Heavy scene with a HUD** (owner's OK 28.11.; `scripts/dlssg-witness/make-heavy-scene.ps1 -Grid 40`: the witness
  scene without its back wall + 1600 cubes + a screen-space canvas with a half-transparent panel, a bar, two text
  lines and a crosshair — scene components only, no HorizonCode; copies of the exports `C:\hwfg\outh` / `outhvk`
  with only the scene and the config changed: 1920x1080 logical = 2400x1350, DLSS at scale 1 = DLAA, GI + GI
  reflections + SSR + SSAO + bloom). 25 s each, the window in front 49/49 samples:

  | API | DLSS-G | rendered fps | shown fps | shown / rendered |
  |---|---|---|---|---|
  | Vulkan | off | 177 | 177 | 1.00 |
  | Vulkan | 2x | 113 | **226** (+28 %) | 2.00 |
  | D3D12 | off | 158 | 158 | 1.00 |
  | D3D12 | 2x | 109 | **218** (+38 %) | 2.00 |

  `DLSS Frame Generation 2x (UI recomposition)`, status 0x0, every interval 240 x2, exit 0, no errors. PrintWindow
  18 s into each FG run (`C:\hwfg\hm_vk_fg2.png`, `hm_d12_fg2.png`): the HUD whole and sharp (text, panel, bar,
  crosshair). The camera is static, so interpolated motion around the HUD (what recomposition is for) is still not
  judged; the field's white cubes sit behind the front ones / in the floor's haze (drawn and traced, little visible). he_tests after all of it: 6622/6623, the one =
  `test_team_sync` "a save goes up" (`waiting == 2` read 0); alone 2 of 3 runs green — the known network flake.
  Help audit clean.
  **DLSS on D3D11** (29.11., hidden editor dumps, cube band vs the AA-off frame, run-to-run noise 0.001): still
  DLSS 0.512 vs jitter-y flipped 0.749 (TAA 0.483); panning (`HE_DUMP_PANMOVE=0.05`) DLSS 0.545 vs motion vectors flipped
  1.025 (TAA 0.569) — the D3D12 signs hold. Log "DLSS 310.9.16 DLAA", 0 errors; D3D12 / Vulkan DLSS dumps unchanged
  (DLAA line, 0 errors). Exported game on D3D11 (background): DLSS active 1600x900, 3953 frames, exit 0, image clean.
  **XeSS on D3D12** (29.11., same witness, noise 0.000-0.001): native still 0.766 vs jitter-x flipped 0.822 / y flipped
  0.943; at 0.5 (Performance) 0.952 vs y flipped 1.975; panning 0.819 vs MV flipped 0.948, at 0.5 1.025 vs 1.487 — the
  chosen signs win everywhere. (TAA 0.483 / pan 0.569: XeSS sits further from the aliased frame, it reconstructs.) Images
  clean, 0 errors; FSR at 0.5 unchanged ("FSR 3.1.6 active 640x360 -> 1280x720").
  **XeSS on Vulkan:** native 0.786 vs x/y flipped 0.842/0.946; 0.5: 0.963 vs 1.970; panning 0.808 vs MV flipped 0.948, at
  0.5 1.034 vs 1.479. With validation (HE_GPU_DEBUG=1): XeSS / DLSS / TAA dumps 0 validation errors (FSR's storage-image
  format warnings are FFX's own and the same with a 1.2 instance, `HE_XESS=0`). Exported game (background): XeSS
  Performance 1600x900 on Vulkan (3780 frames) and D3D12 (3649), exit 0, images clean; Vulkan DLSS-G with the 1.3
  instance: loaded, UI recomposition, status 0x0 every interval (1.00: background, as before).
  Without Streamline (`HE_DLSS=0`, what an AMD / Intel GPU gets) XeSS appends a `VkPhysicalDeviceVulkan12Features` beside our
  timeline / buffer-device-address structs (VUID) — folded in too; both chains now 0 validation errors. Vulkan FSR FG with
  the 1.3 instance (game, background, validation on): proxy made, 1 generated per rendered, exit 0; its validation output
  (FFX storage-image formats, objects alive at vkDestroyDevice) is message for message the same with `HE_XESS=0`.
  The editor's bundled game runtime (`deploy/Editor/Game/HorizonEngine`) carries libxess*.dll + both INTEL_* texts, so an
  in-editor export ships them. `XessSr::jitter` unit-tested (test_upscaler_fallback: range, 8 / 32 / 72 phases).
  **DLSS-G with a moving camera** (29.11., in front, owner's OK; heavy HUD scene, 2400x1350 DLAA, new witness switch
  `HE_GAME_CAMSWEEP=25`: the scene camera yaws ±25° over 4 s, GameApplication): Vulkan 171 fps → 114 rendered / 229
  shown, D3D12 159 → 108 / 217 — 2.00 in motion on both, status 0x0, every 240-frame interval all x2, 0 errors, exit 0;
  the Vulkan number re-earned on the 1.3 instance. Screenshots mid-pan (`C:\hwfg\sw_*_fg.png`): HUD text and bar whole and
  sharp over the moving sky behind the half-transparent panel, no double edges. Still not judged: what a generated frame
  alone looks like (PrintWindow catches whichever frame is on screen), fast motion, disocclusion.
  **XeSS-FG on D3D12** (in front, same scene and pan, XeSS native AA): 153 fps without → 111 rendered / 223 shown with 2x
  (+46 %), status 0x0, Reflex reported off while XeLL ran, 0 errors, exit 0; HUD whole and sharp mid-pan. DLSS-G on D3D12
  after it unchanged (109 / 218). In the background XeSS-FG still shows 2.00 (it paces itself on non-Intel GPUs) but the
  rendered rate is throttled (~58 fps). Editor dump with XeSS + XeSS-FG loaded: 0 errors.
  **Game DLL trap:** building HorizonGame refreshes `build/engine_bundle/HorizonEngine.dll`, but `deploy/Game` only when
  the exe relinks — copy the bundle's DLL into a test export, or the run measures the old code.
  **Witness trap:** `cap.ps1` clears `HE_DUMP_*` only — an `HE_FSR_*`/`HE_TAA_*` switch set for one capture stays
  set for every later capture IN THE SAME PowerShell call. Set them explicitly (=0/=1) per capture.
- **Not verified:** FSR 4 (needs an RX 9000); Vulkan FG on AMD hardware or a GPU whose graphics family has one queue
  (the present queue then comes from another present-capable family: untested), Vulkan FG in fullscreen; GPU particles (D3D12 draws none: CPU particles are tail
  draws, covered by the mask); the mip bias in motion (more shimmer is AMD's trade-off); the RVT bias on the tile
  landscape (same lookup text, only the auto landscape was captured) and with a camera in motion (finer pages are
  wanted than the distance rings hold: they fall back, not looked at); a player choice through
  `settings.setUpscaler` / `setFrameGeneration` in a running game (rows unit-tested;
  the game ran with config keys / `HE_GAME_FRAMEGEN`); FG with a camera in motion judged by eye (counted only);
  FG in fullscreen and across a window resize (code path: `destroyFrameGen` before `ResizeBuffers`);
  `he_perf_capture` in the real loop (the hidden editor drew no viewport here). RVT page ticks: the still bracket
  already rebuilt the post set in Enter and (page size ≠ viewport) in Leave; while upscaled Leave also resets FSR's
  history, like TAA's before — a landscape streaming pages at 0.5 was not looked at.
- **Decisions:** the dispatch sits before motion blur, unlike MetalFX; FSR's own sharpening takes AA Sharpness.
  Render scale on D3D12 only through FSR (no bilinear fallback); no supersampling (> 1 counts as 1).
  Particles get FSR's reactive mask, not velocity (AMD's guidance for alpha-blended effects).
  Frame generation 2× only: FSR 3.1's swapchain path generates one frame. DLSS-G offers
  up to the GPU's reported maximum, at most 6× (item 23). FG renders at most ~half the frames it would without (pacing), as AMD's.
  Reflex: the player's mode, default On where it runs (changed from "only with DLSS-G"), at least On with DLSS-G.
  DLSS-G's UI buffer = the UI drawn twice (cheap: a few hundred quads) instead of a separate UI target + composite.
  Vulkan DLSS-G: optical flow in Streamline's interop mode (no exclusive optical-flow queue family taken).
- **Not verified (DLSS):** an RTX 20/30/50 GPU and other drivers; DLSS with DLSS presets other than the default; a
  user switching DLSS -> FSR -> FSR FG at run time (the FG swapchain is native, Streamline then sees no presents —
  documented as harmless while DLSS is off, not driven); NVIDIA's marks as images (only text attribution in the
  About box; the export credits are the game's job, said in the AA help); DLSS on the editor's secondary windows.
- **Decisions (29.11.):** XeSS on D3D11 not taken (Intel: Arc only — unverifiable on the RTX 4070). XeSS-FG composites
  the UI (hudless + UI tagged) rather than Intel's default UI interpolation. XeSS 3 forces a Vulkan 1.3 instance where the
  loader has it (`HE_XESS=0` = 1.2). The template menu offers frame generation as on/off (2x); 3x-6x are Preferences' / a script's.
- **Not verified (XeSS):** Intel Arc (XMX path, XeSS-FG > 2x, Intel's driver pacing); an AMD GPU (the non-NVIDIA Vulkan
  chain was simulated with `HE_DLSS=0`, not run); XeSS-FG in fullscreen, across a resize, and switched off and on again;
  XeLL's latency measured (only its markers and sleep run).
- **Open:** native optical flow on Vulkan (interop runs); DLSS MFG / FSR 4 witnessed on an RTX 50 / RX 9000 (built, item
  22/23: an owner of one runs the export with `HE_DLSS_FG_STATS=1` in front / reads the `FSR … active` line); Reflex Test Utility /
  FrameView pacing; a generated frame judged on its own (fast motion, disocclusion); FSR 1 on Metal and the Metal mip bias
  (Mac); GL built-in material's mip bias (kUnlitFS has no slot); XeLL's sleep still at Render()'s start (Intel, under
  XeSS-FG). Website section live since 30.11. (HC-Website aa09e28), EditorHelp links rendering#upscaling.
- **Next:** (1) a Mac session: FSR 1 / mip bias on Metal, HE_DUMP_FOLIAGETEST on the tile world for the cut-out witness;
  (2) owners of an RTX 50 / RX 9000: the 4x/6x + dynamic DLSS-G and FSR 4 lines; (3) a latency measurement of Reflex /
  Anti-Lag 2 at the input point (FrameView, AMD's overlay). Witness: `rungamefocus.ps1 -Extra "HE_GAME_CAMSWEEP=25 HE_GAME_FRAMEGEN=2"` + `fgstats.ps1`; AMD paths on
  NN-WS03's iGPU with `HE_D3D_ADAPTER=amd` / `HE_VK_DEVICE=amd`. Push with `HEAD:claude/upscaling-fsr-dlss-xess`.

## Handoff — step 20: MetalFX on the Mac (spatial scaler, frame interpolation), 29.11.2026

- **Topic / step:** Hive topic 356, step 20, branch `claude/upscaling-fsr-dlss-xess`; all in `MetalRenderer.{h,mm}` plus the
  settings glue named below.
- **The "corner" bug was not the scaler.** MetalFX temporal was opt-in (`HE_METALFX=1`) because its output sat 1:1 in the corner. A
  standalone probe (spatial, temporal, interpolator, the engine's formats and sizes) upscaled correctly; in the engine a readback of the
  scaler's output was right too. The tonemap pass over the upscaled image used `m_hdrDepth` (scene size) under an output-size colour
  attachment, and a render pass draws into the intersection of its attachments. Fix: `m_mfxDepth` (output size, memoryless where the
  GPU can), used by the tonemap pass when MetalFX ran. MetalFX is now on by default (`HE_METALFX=0` turns it off). Also
  `depthReversed = NO` on the temporal scaler (the engine's depth is GL ndc z).
- **Spatial scaler** (`EnsureMetalFX`, MetalRenderer.mm:15611): when `newTemporalScalerWithDevice` returns nil and the output is
  larger than the input, an `MTLFXSpatialScaler` (colour mode HDR) takes over. Probed on the M5: the temporal scaler is made up to
  3.003x per axis and not at 3.125x; the spatial one up to at least 4x (render scale goes down to 1/4). Spatial needs no history, so
  `m_taaJitter` is 0 for that frame (settled before the raster, in the jitter block). The velocity pass still runs (cost, see Next).
- **Frame interpolation** (`FrameGenWanted`, `EncodeMetalFxInterpolate`, the present loop in `EncodeFrame`): `MTLFXFrameInterpolator`
  built with the temporal scaler (`descriptor.scaler`), colour = the scaler's HDR output at output size, previous frame = the
  scaler output of the frame before (the two textures swap, no copy), depth and motion at render size, no UI texture. The generated HDR
  is tonemapped into `m_fgLdr`, and each rendered frame presents TWO drawables: generated first, real second. Each pass is FXAA +
  `EncodeUIPass` over its own image, so the UI is drawn onto both at its own place and never interpolated; the ImGui overlay only on
  the real one. Conditions: game window (`!offscreen`, primary), `Capabilities::maxFrameGeneration` = 2 (temporal scaler + macOS 26 +
  `MTLFXFrameInterpolatorDescriptor supportsDevice`), `SetFrameGeneration(2)`, and **VSync on** (pacing is the display's: the second
  present takes the next refresh; with sync off both would land in one). `settings.setFrameGeneration` works with MetalFX as the
  upscaler (PlayerSettings.cpp `frameGenerationMax`, same `maxFrameGeneration` as FSR: a backend has only one of the two).
- **Frame counter:** `FrameGpuStats::framesShown` (2 while the interpolator exists) → F10 stats card row `Shown 286 FPS (2x)`
  (DevStatsTile.cpp); `HE_MFX_FG_STATS=1` logs `frames (FG on): N generated / M rendered` every 240 frames (D3D12's `HE_FSR_FG_STATS`).
- **Verified** (hidden HorizonGame from the Catania export's data, Apple M5, macOS 27.2, release build, `/tmp` scratch rig):
  temporal 0.5 and 1.0 and spatial 0.25 fill the frame (images attached to the topic); FG 2x: 720 generated / 720 rendered, 0 errors,
  a run under Metal API validation (`MTL_DEBUG_LAYER=1`) printed nothing for the scaler and the interpolator; the final drawables of both presents (read back after
  AA + UI) show scene and splash UI at drawable resolution, mean difference 0.09/255 in a static scene; `test_player_settings`,
  `test_dev_stats_tile`, `test_upscaler_fallback`, `test_mcp_tools_settings` green, full ctest 410/410 green, `editor_help_audit.py --check` clean (1300/1300).
  The witness images and the first full ctest were on the branch before the XeSS commits (`a03566a4e`..`97f3cfbf0`); after
  rebasing onto them the full ctest (one red: the game-build-config fixture, fixed upstream by `e5a348f2c`) and an FG run were
  repeated, and after the last rebase the game and tests were rebuilt and the settings / stats / fixture tests and an FG run
  repeated. The branch before `97f3cfbf0` did not link on macOS with MoltenVK (`VulkanRenderer.cpp` called the Streamline
  stubs, only built on Windows); `97f3cfbf0` builds them everywhere.
- **Pacing is unproven on screen:** both presents go on one command buffer with a bare `presentDrawable:`; with the layer's
  display sync on they should take two successive refreshes (the design relies on it), but a hidden window is never presented
  (`presentedTime` 0), so only "generated / rendered" was counted. If a visible run shows the generated frame replaced inside one
  refresh, `presentDrawable:afterMinimumDuration:` on the generated drawable is the one-line fix.
- **Render scale > 1 with MetalFX** (the clamp allows 2.0): neither scaler is made (temporal refuses to downscale, spatial is gated to
  upscaling), yet the frame is still jittered with no resolve: pre-existing, narrower now.
- **Not verified:** interpolation quality in motion (the test scene's camera is static; needs a scripted pan); the real display
  pacing (a hidden window is never presented: `presentedTime` stays 0, so the "display took" counter reads 0 there); macOS 26
  (only macOS 27.2 here: the 27-only properties are not used, `prevColorTexture` is always supplied); an Intel/AMD Mac (memoryless
  depth falls back to private storage by `supportsFamily:`); the editor (FG is game-window only; MetalFX AA itself runs there through
  the same `EncodeMetalFX`, not looked at in the editor UI); FXAA at 0.5 vs the pre-change binary is not byte-compared (the
  pre-change capture had no `HE_SKY_TIME` pin), only seen to render the same scene.
- **Found, not fixed:** with render scale < 1 the game's UI (the splash) is laid out for the scene size, not the output (box in
  the corner at 0.5, with FXAA too, before this step). The camera near/far/FOV derivation for the interpolator is the third copy of
  D3D12Renderer.cpp:15660 / Vulkan's; a shared helper beside `UpscaleMipBias` would end that (touches IRenderer.h: full rebuild).
- **Next:** (1) the UI layout size under render scale on Metal's direct path; (2) a scripted-pan witness for interpolation in motion;
  (3) skip the velocity pass while the spatial scaler is in use; (4) Metal's mip bias under MetalFX (still open, see above).

## Handoff — Metal: FSR 1, mip bias, UI size, step 28 (30.11.2026, Mac)

- **Topic / steps:** Hive 356, steps 7 (FSR 1 on Metal), 4 (Metal half of the mip bias), 28; branch
  `claude/upscaling-fsr-dlss-xess`, commits 38e03b2c1, 64b7ad23c. Only `MetalRenderer.{h,mm}`, `HE_Rendering/CMakeLists.txt`
  (RendererMetal links `he_fsr1`), `Fsr1.h` comment, this doc.
- **FSR 1 on Metal** (the 30.11. contract above): `Fsr1Glsl` (MetalRenderer.mm:15929) is Vulkan's `fsr1_easu.frag` /
  `fsr1_rcas.frag` with `Fsr1::headerText` spliced in; `EnsureFsr1Pipelines` (:15952) translates it once with
  `he::shaderc::compile(..., Target::Msl)` (push constant → `[[buffer(0)]]`, InputTex → texture/sampler 0, entry `main0`) and
  pairs it with the AA slot's `fxaaVertex`. Frame (:20189): `fsr1Scaled` = render size < output, AA is not a working MetalFX,
  pipelines ready, `HE_FSR1` not `0`. `EncodeFsr1` (:16029) runs the AA slot (FXAA / SMAA / TAA sharpen / blit) at the render
  size into `m_fsr1In` (depth `m_hdrDepth`), then EASU into `m_fsr1Easu`; RCAS (`rcasStops(AA Sharpness)`) replaces the AA
  slot in the editor viewport pass (:20698) and the game's direct pass (:20774), UI after it. Log line
  `MetalRenderer: FSR 1 (EASU + RCAS) WxH -> WxH`. A translation/compile failure logs a warning once and keeps the old
  bilinear stretch. TAA + scale = TAA at the render size, then EASU (as on the other backends).
- **Mip bias** (:20198): `m_texMipBias = log2(render / display)` (UpscaleMipBias + 1, no AMD −1, the FSR 1 contract's form;
  used for MetalFX too) while MetalFX or FSR 1 scales; read through `TexMipBias(width)` (MetalRenderer.h), so only passes at
  that scene width get it: built-in albedo `bias(scene.aaParams.y)` in `fragmentMain` and `gbufferMain`, graph materials
  `giParams[3]` = `HE_TEX_BIAS` in `FillMaterialLighting` and the G-buffer fill. `HE_MFX_MIPBIAS=0` is the control.
- **UI size** (64b7ad23c): `EncodeScene` took the UI extract at the render size, so with scale < 1 the game's UI sat in the
  top-left corner (step 20's "found, not fixed", also with FXAA). It now gets `outW/outH`, like OpenGL's `dispW`.
- **Step 28:** the presented handler is attached only with `HE_MFX_FG_STATS=1` (static moved before the present loop).
- **Verified** (Apple M5, macOS 27.2, release; editor `he_shot.py` Metal dumps, `HE_SKY_TIME=30`; game = fresh deploy in a
  scratch rig with Catania's export data symlinked, its config.json copied and edited):
  - editor SHADOWINSTTEST FXAA 0.5: FSR 1 640x360 → 1280x720, image whole and in place; horizontal gradient 1.23 vs bilinear
    (`HE_FSR1=0`) 0.99, native 2.26.
  - MIPTEST (checker floor) at 0.5, bias on vs `HE_MFX_MIPBIAS=0`: FSR 1 deferred 0.351/255, forward (`RENDERPATH=0`) 0.352,
    MetalFX 0.362; MetalFX at 1.0 0.016 (= noise, bias 0). Floor contrast FSR 1 1.97 (native 1.98, unbiased 1.54).
  - game, FXAA 0.5, direct to window 1280x720 → 2560x1440 under `MTL_DEBUG_LAYER=1`: no validation message, exit clean;
    captures (offscreen path) EASU 0.858 vs bilinear 0.752 gradient; TAA 0.5 runs FSR 1 too; splash UI full-frame at 0.5.
    At scale 1 the UI change is a no-op by construction (uiWidth == width); the game's md5 match there only saw the splash.
  - MetalFX FG 2x: with `HE_MFX_FG_STATS=1` 480 generated / 480 rendered, without it no stats line; 0 errors both.
  - First scaled frame: `FSR 1 pipelines ready (GLSL -> MSL + compile, 13 ms)` (logged once; render thread).
  - Editor scale 1.0 after the UI change vs before: 0.010/255, run-to-run noise 0.007 (sky lower band only).
  - GPU time (step 25, Mac half; `GPUTIME=300,2560x1440`, SHADOWINSTTEST night sky, 2 interleaved rounds, medians agree to
    0.2 ms): FXAA 1.0 116.2 → FSR 1 0.5 62.9 ms; MetalFX 1.0 63.8 → 0.5 25.1 ms. Native FXAA's 116 vs MetalFX-native 64 is
    the sky (temporal modes take a cheaper cloud path), not the scaler; not looked into.
  - OpenGL on macOS (GL 4.1, the shim): `he_shot.py RHI=OpenGL AA=1 RENDERSCALE=0.5` logs FSR 1 640x360 → 1280x720 and
    renders the same picture as Metal's FSR 1 (not flipped; 2.4/255 apart, the backends' usual difference).
- **Not verified:** the graph-material half of the bias (`giParams[3]` → `HE_TEX_BIAS`) in a picture: wired like D3D12 /
  Vulkan, but MIPTEST is a plain material and the MATTESTASSET sphere did not come into frame with CAMZ=6 / MATTESTPOS=0,0,0;
  the built-in albedo of skinned / instanced draws; the direct path's image (only the log + validation; the drawable is not
  read back); RCAS answering AA Sharpness (no dump knob; TAA + scale sharpens twice, TAA's slot then RCAS, as D3D11 / D3D12);
  `HE_DUMP_FOLIAGETEST` on the tile world (Windows' Next: not attempted, it needs the tile-world setup, not Metal work); a build without the translator (`HE_ENABLE_SHADERC=OFF`: should fall back,
  not run); an Intel/AMD Mac; `giRvtAlbedo` (GI ray-hit RVT lookup, MetalRenderer.mm ~2986/3519) left unbiased on purpose
  (ray footprint, not a raster pixel); `MetalLandscape.mm` / `MetalShaderManager.mm` shaders not looked at for the bias;
  `test_*` beyond the he_tests run in the Hive post.
- **Fallen:** `test_editor_help` was red locally since a5fae1b10 (rendering#upscaling not in the shipped manual bundle; no CI
  run had covered that commit yet). 858953e7f adds only Website aa09e28's `quality` / `upscaling` sections and the performance
  row to the bundle's rendering page (68e50b12a had swapped the whole page and lost its volumetric-fog / weather-sound text).
  `build_docs_bundle.py` against this Mac's Website checkout would DROP sections the bundle has (water, GitHub, audio): they
  come from a docs source that is not here. Whoever holds it should regenerate. Full ctest: 411/411.
- **Next:** see the update below.

### Update, same day: visible window, step 4 on GL, tests, docs

- **MetalFX FG pacing (ed4d16f5c):** visible window, 60 Hz MacBook Air, Catania, MetalFX 0.5, FG 2x, `HE_GAME_CAMSWEEP=25`,
  1500 frames: before 77 s (19.5 rendered / 39 shown per s; FG off: 26 s = 57 fps), the whole frame was one command
  buffer committed after the wait for the second drawable. Now the scene + generated present are committed first: 51 s
  = 29.2 rendered / 58.5 shown, the display took 2877 of 2880 drawables (`HE_MFX_FG_STATS=1`). GPU frame-time handlers
  read the first buffer's start.
- **FSR 1 direct path picture:** the game window (MetalFX off, FXAA 0.5) captured through a scratch `.app` wrapper
  (`screencapture` has no recording right here): scene fills the window, splash UI full-window. Not committed.
- **Step 4 on GL (40cbed3a5):** `uTexBias` in kUnlitFS (forward / skinned / instanced) and the G-buffer FS, one per-frame
  `m_texBias` in DrawScene that also feeds `HE_TEX_BIAS`. MIPTEST GL 4.1 at 0.5: 0.44/255 bias vs `HE_FSR_MIPBIAS=0`
  (forward and deferred), floor contrast 2.67 vs 2.10 (native 2.79); scale 1 identical.
- **Graph-material bias on Metal, witnessed:** AUTOLAND 512, `HE_RVT=0`, FSR 1 0.5: 1.37/255 deferred, 1.33 forward;
  with RVT forward 0.94; deferred + RVT 1.96 with `HE_DUMP_FRAMES=300` (far / mid band gradient 1.14 / 1.45 vs unbiased
  0.87 / 0.98, native 1.04 / 1.50). **Dump trap:** with the default frame count deferred + RVT reads 0.0 and harvests no
  RVT feedback (0 keys; forward 375): the RVT consumer's G-buffer pipeline is still building in the background
  (`pendGB`), and a pending material is skipped until it lands. Not an engine bug; with 300 frames deferred harvests
  25504 keys. Give RVT dumps on Metal's deferred path `FRAMES=300`.
- **Tests (0caa6f92a):** `Fsr1::glsl` moved into he_fsr1; `test_fsr1` translates EASU + RCAS to MSL and checks the bindings
  (guards Metal's silent bilinear fallback). Modes → scale (`test_player_settings`), Halton (`test_temporal_aa`), XeSS
  jitter and the fallback chain (`test_upscaler_fallback`) were already covered.
- **Docs:** release-notes text above; manual bundle's `upscaling` section; EditorHelp Frame Generation. Website: commit
  ba9fe7c on branch `docs/upscaling-mac` of the Website repo (from origin/main; the local `main` has an unpushed
  "Update" commit and was left alone), **not pushed, not deployed**: needs the owner.
- **Next:** (1) Website: push/merge `docs/upscaling-mac`, deploy (owner); (2) skip the velocity pass under the spatial
  scaler; (3) Windows: GPU-bound step-25 run on NN-WS03.

## Handoff — Step 25: witness and performance pass, every mode, flights, frame times (30.11.2026, NN-WS03)

- **Topic / step:** Hive 356, step 25; branch `claude/upscaling-fsr-dlss-xess`; doc-only change (this file). `scripts/he_flythrough.py`
  named in the step does not exist on this branch — it is topic 355's unmerged work on `claude/landscape-migration`
  (`git log --all -- scripts/he_flythrough.py`). Used the flight mechanisms already here instead: editor `HE_DUMP_PANYAW`
  (yaw per frame) and game `HE_GAME_CAMSWEEP` (sinusoidal yaw sweep, `scripts/dlssg-witness`), per rule 2 (no speculative
  generality) and rule 8 (small diff) — asked the queen whether that substitution needs recording differently, open at
  the time of this handoff.
- **Build:** fresh `HorizonEditor` in this worktree (`out/build/x64-release`, `-DDEPLOY_DIR=out/deploy`, configure confirms
  FSR SDK 2.4.0, Streamline 2.14.16 + DLSS, XeSS SDK 3.0.2 all enabled). The newest commit touching `src/HE_Rendering` /
  `cmake/HeFidelityFX.cmake` / `cmake/HeStreamline.cmake` at the time (0caa6f92a) only touches Metal + the shared `Fsr1.cpp`,
  so the pre-existing D3D12/Vulkan exports under `F:\hwfg` (FSR SDK/Streamline/XeSS DLLs from 27.-28.11.) were not stale
  and were reused for the game-side measurement instead of re-exporting.
- **GPU time** (editor, headless, `HE_DUMP_SHADOWINSTTEST=1 HE_DUMP_GI=1 HE_DUMP_SKYTEST=1`, `HE_DUMP_GPUTIME=300,3840x2160`
  — upsized from the doc's usual 2560x1440 so the scene stays GPU-bound on the 4070, per steps 24-27's finding that this
  scene is bimodal/CPU-light at 2560x1440 without it; `HE_HIDDEN_WINDOW=1`, scratch `APPDATA`, `HE_COLLAB_OFFLINE=1`,
  `HE_NET_LOOPBACK_ONLY=1`). 2 interleaved rounds, D3D12 + Vulkan, TAA baseline + FSR/DLSS/XeSS × Native/Quality/Balanced/
  Performance/UltraPerformance (scale 1 / 1÷1.5 / 1÷1.7 / 0.5 / 1÷3, `PlayerSettings.cpp::scaleOf`). 64/64 runs clean
  (`exited=True`); round-to-round spread mostly < 1 ms, Vulkan up to 1.33 ms (matches the doc's known ±1.5 ms Vulkan
  run-to-run noise). Average of the 2 rounds' medians:

  | Backend | Method | Native | Quality | Balanced | Performance | UltraPerf | speedup Native→UltraPerf |
  |---|---|---|---|---|---|---|---|
  | D3D12  | TAA (baseline) | 32.61 ms | – | – | – | – | – |
  | D3D12  | FSR  | 28.99 ms | 15.15 ms | 14.75 ms | 11.21 ms | 6.70 ms | 4.33× |
  | D3D12  | DLSS | 35.58 ms | 15.20 ms | 15.25 ms | 12.91 ms | 8.01 ms | 4.44× |
  | D3D12  | XeSS | 30.26 ms | 15.80 ms | 15.11 ms | 12.35 ms | 7.72 ms | 3.92× |
  | Vulkan | TAA (baseline) | 31.69 ms | – | – | – | – | – |
  | Vulkan | FSR  | 33.94 ms | 17.60 ms | 14.81 ms | 11.23 ms | 6.40 ms | 5.30× |
  | Vulkan | DLSS | 33.13 ms | 17.83 ms | 15.73 ms | 13.11 ms | 8.00 ms | 4.14× |
  | Vulkan | XeSS | 33.43 ms | 18.33 ms | 15.86 ms | 12.21 ms | 7.34 ms | 4.55× |

  All three upscalers' own Native point costs about the same as (D3D12) or a little more than (Vulkan) plain TAA — the
  upscale pass itself is not free even at scale 1 — and GPU time falls roughly with render area as the mode gets more
  aggressive, flattening a little toward UltraPerformance (fixed-cost passes stay at output size). Full per-round CSV:
  `.hive/dateien` attachment `step25-gputime-results.csv`.
  **Render size actually used, from the log:** only FSR logs a confirming line (`D3D12Renderer: FSR 3.1.6 active
  (853x480 -> 1280x720)` for Quality, `(427x240 -> 1280x720)` for UltraPerf — exact `scaleOf()` ratios). DLSS and XeSS
  log no equivalent "active (WxH -> WxH)" line anywhere in `HorizonEngine.log` at any mode; that they did scale is
  inferred from the GPU-time curve tracking FSR's own curve, not read directly from a log line. **Not verified:** whether
  DLSS/XeSS silently snap to a different internal ratio than `scaleOf()` gives them (the research briefing flagged this
  risk, `StreamlineDlss.cpp:89`'s own `sl::DLSSMode` table) — would need a renderer-side log line to close out, left for
  whoever next touches `StreamlineDlss.cpp` / the XeSS backend.
- **Pictures** (editor, D3D12 only, same scene; `HE_DUMP_FRAMES=40`, still + `HE_DUMP_PANYAW=0.5` for 40 frames = "in
  flight"; cropped to the shadow-cube row, `(300,470)-(980,710)` of the 1280×720 dump — the full frame is mostly night
  sky and only diluted the signal). Mean abs pixel diff (0-255) against TAA-native, same crop:

  | Method | Native | Quality | Balanced | Performance | UltraPerf |
  |---|---|---|---|---|---|
  | FSR  | 0.97 | 1.52 | 1.58 | 1.73 | 2.17 |
  | DLSS | 0.91 | 1.37 | 1.47 | 1.83 | 2.35 |
  | XeSS | 1.17 | 1.41 | 1.43 | 1.48 | 1.72 |

  Monotonic for all three: more aggressive upscaling moves further from native, visible in the crop as softer cube
  edges and smeared star speckles (`still_FSR_Native_crop.png` vs `still_FSR_UltraPerf_crop.png`, attached). Still-vs-pan
  (same mode, same crop — how much the 0.5°/frame yaw itself moves the image, i.e. temporal stability in motion) is
  also monotonic per method: TAA-native 1.68, FSR 1.63→2.71 (Native→UltraPerf), DLSS 0.89→1.55, XeSS 0.46→1.30. FSR's
  motion delta is consistently the largest of the three at every mode; not dug into further (no ground-truth motion
  field here, only the two dumps). 32/32 shots captured; BMPs + 7 PNG crops + logs kept under `F:\hwfg\step25\pics`
  (not in the repo), representative crops attached.
- **Game frame time in flight** (exported games, light FG-witness scene — `make-heavy-scene.ps1`'s small `$In`, not the
  GI-heavy editor scene above — reused `F:\hwfg\out356`/`outvk356` (FSR) and `out356dg`/`outvk356dg` (DLSS) rather than
  re-exporting; `data\config.json`'s `RenderScale` edited per mode, restored to 0.5 after). `scripts/dlssg-witness\
  rungamefocus.ps1 -Background` + `HE_HIDDEN_WINDOW=1 HE_BACKGROUND_FPS=0 HE_GAME_CAMSWEEP=25`, 18 s each, rendered fps
  from the `frames (FG off): N generated / M rendered` lines (median of per-240-frame intervals, first interval
  dropped). 20/20 clean:

  | Backend | Method | Native | Quality | Balanced | Performance | UltraPerf |
  |---|---|---|---|---|---|---|
  | D3D12  | FSR  | 505 fps | 881 fps | 1013 fps | 1182 fps | 1250 fps |
  | D3D12  | DLSS | 482 fps | 739 fps | 814 fps | 822 fps | 1053 fps |
  | Vulkan | FSR  | 428 fps | 649 fps | 649 fps | 643 fps | 649 fps |
  | Vulkan | DLSS | 415 fps | 603 fps | 640 fps | 643 fps | 647 fps |

  D3D12 keeps scaling with the mode all the way to UltraPerformance; Vulkan flattens at ~645-650 fps (1.54-1.55 ms/frame)
  from Quality onward for both methods — this light scene goes CPU-bound on Vulkan's frame submission before the GPU
  upscale cost does, so render scale below Quality buys nothing more there. Not dug into further (not this step's scene;
  the heavy GI scene above is GPU-bound throughout and shows no such floor).
- **Pitfall hit and fixed:** running the game-capture script a second time (to pick up a log-copy fix) without stopping
  the first background run left two copies racing on the same `data\config.json` files and the same result log —
  `TaskStop` both, `taskkill /F /IM FgWitness.exe`, wipe the result dir, one clean re-run. The fix itself: `rungamefocus.ps1`
  copies `<export>\HorizonEngine.log` right after killing the process (`HE_HIDDEN_WINDOW` keeps `CloseMainWindow()` from
  finding a window at all, so every run times out and gets force-killed); the 500 ms it then sleeps is not always enough
  for the file to unlock, so the copy silently failed under `-ErrorAction SilentlyContinue`. Worked around from the
  outer script with a retrying copy (10 × 500 ms) instead of touching the committed script.
- **Not verified:** the Mac per-mode sweep (Quality/Balanced/Performance/UltraPerformance × MetalFX/FSR1, in flight) —
  the Mac section above only has scale 1.0 and 0.5 (the step-26/28 handoff's own GPU-time numbers). Asked the queen
  (`hive_request` #191, open at the time of this handoff) whether that is this step's scope or a separate Mac bee's.
  Also not verified: whether DLSS/XeSS actually land on `scaleOf()`'s exact ratio (see above); XeSS and the game (no
  exported XeSS game was on hand; covered DLSS + FSR only for the game table per the bounded matrix agreed with the
  reviewing model); frame generation on/off in any of this pass (out of scope for "every mode" as read — modes are the
  render-scale presets, FG is its own axis already covered in steps 14-23).
- **Next:** Mac per-mode table (owner/Mac bee); a DLSS/XeSS renderer-side log line confirming the render size they
  actually chose, for the same reason FSR already has one.

## Handoff — XeLL on its own, without XeSS-FG (10.12.2026, cloud, release/0.8.0)

- **What:** Intel XeLL is the player's low-latency switch next to Reflex (NVIDIA) and Anti-Lag 2 (AMD), also without
  frame generation. `XessFg::init(device, intelGpu)` (`Backends/Xess/XessFg.cpp`) now makes the XeLL context first and
  XeSS-FG on top; if XeSS-FG is missing (no DLL, `HE_XESS_FG=0`, GPU refuses) XeLL stays on an Intel adapter only.
  `setLowLatency(bool)` from `D3D12Renderer::SetLowLatencyMode` (mode >= 1); ignored while XeSS-FG is on (keeps XeLL on).
  Capability `IRenderer::Capabilities::supportsXeLL` → `settings::GraphicsSupport::xell` → `settings::lowLatencyTech()`
  ("Reflex" / "AntiLag2" / "XeLL") → script API `Engine::Rendering::XeSS::LowLatency` (`XeSSLowLatencyMode` Off, On),
  third-person settings menu branches Reflex → XeLL → Anti-Lag 2.
- **Sleep moved to the input point** (closes the open item above): `XessFg::inputPoint(frameId)` in D3D12's
  `LatencyInputPoint` hook sleeps and marks SimulationStart before input, Streamline's one-start-per-rendered-frame rule;
  `beginFrame` in Render does it only if the hook did not run. Applies to XeLL under XeSS-FG too.
- **Reflex** is suspended while XeLL sleeps (`suspendLatency(swapchainReplaced() || lowLatencyActive())`).
- **Why not Vulkan / D3D11 / non-Intel:** the XeSS 3 SDK ships XeLL for D3D12 only (no `xell_vk.h`); Intel: "XeLL on its
  own (without XeSS-FG) is not supported on non-Intel hardware" (intel.com XeSS developer page, checked 10.12.).
- **Verified:** Linux build + `he_tests` (test_player_settings XeLL case, XeSSLowLatencyMode order in
  test_third_person_template). **Not verified:** the Windows `HE_HAVE_XESS` code was not compiled (no Windows toolchain
  in the container) and nothing ran on an Intel GPU. **Next:** Windows build; on an Arc / Intel iGPU check the log lines
  `XeLL available (low latency, without XeSS-FG)` and `XeLL: low latency on`, and PresentMon latency with the switch on/off.
