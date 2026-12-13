# GPU-driven step 15: kept sun cascades (shadow page cache), Metal

Hive topic 384, step 15 (virtual shadow maps). Stage A1 of the plan: the sun's cascades are no longer drawn from
scratch every frame; only the 128-texel pages that changed are drawn again.

## Why

Präsi (Metal, HE_GPU_CULL=1, 2840x1528): GPU 84 ms, of which the shadow pass 39.1 ms, all of it in the three sun
cascades (the two local layers cost ~0): ~31 ms static meshes, ~8 ms foliage. Nothing in the scene moves; the sun
stands still (dayNightCycle on, autoAdvance off). A frozen shadow pass gave GPU 46.5 ms with a 2-pixel image change.

## What

* `HorizonRendering/ShadowCache.h` / `src/ShadowCache.cpp` (`HE::ShadowPageCache`, backend-free): per cascade, which
  rects to draw again this frame, and by how many texels the kept map moved. Two maps per cascade: the **static** one
  (meshes, landscape) and the **final** one (static map plus foliage and skinned meshes over it). A moving camera
  changes foliage levels (straddler jobs), so it redraws the final map's rects from the static map, not the meshes.
  Sources of change: objects (hash per entity+ordinal: transform, bounds, mesh, LOD, material, sections), foliage jobs
  (hash, straddlers on camera move), boxes drawn anew every frame (skinned, a WPO foliage layer, a WPO Masked caster:
  this and last frame's place), the band uncovered by a moved cascade, and an epoch (texture, mesh/material/texture
  invalidation, content epoch, a shadow mask pipeline still compiling, world, GPU-cull switch) that redraws
  everything. The tile landscape is a moving caster: its patch levels follow the camera and the provider cannot be
  asked without taking the frame's uploads, so it is drawn in the final maps, whole, whenever the camera moved or a
  tile changed.
* `RenderExtractor.cpp` (fitDirectionalShadow): the cascade depth basis is anchored (eye distance along the light in
  half-cascade-radius steps, light-axis view instead of lookAt), so a kept map stays valid while the camera moves.
  Depth range grows by at most two steps (biases are fractions of it). Image vs the old extractor: 785 px > 8.
* Metal (`MetalRenderer::UpdateShadowCache`, `EncodeShadowMap`): `m_shadowStaticTex` (second cascade array), shift via
  blit through `m_shadowScratch`; a rect is its own shadow view with `cropViewProj` and the viewport on the rect; pass 1
  = static casters into the static map (rect cleared with `vertexShadowClear`), pass 2 = blit static rect into the
  cascade, then foliage + skinned. Clean cascades draw nothing. `HE_SHADOW_CACHE=0` = old path,
  `HE_SHADOW_CACHE_LOG=1` = pages per frame.
* `EditorCamera.cpp`: `HE_PERF_CAM_STOP=N` ends the scripted motion after N updates (deterministic end pose for image A/B).

## Verified (Präsi, Metal, HE_GPU_CULL=1, pin_run)

| Case | GPU p50 off → on | Shadow pass off → on |
|---|---|---|
| Camera still | 84 → 46 ms (12.3 → 22.9 fps) | 39.1 → ~1.6 ms |
| Flying (HE_PERF_CAM_FLY=0.05) | 92.4 → 63.7 ms | 44.5 → 16.5 ms |
| Turning (HE_PERF_CAM_SPIN=0.003) | 80.2 → 55.9 ms | 39.5 → 14.2 ms |

Images (HE_SKY_TIME=30, same frame): still on/off 2 px > 8 (0 px without HE_GPU_CULL); after flying 200 updates and
stopping 0 px (with and without HE_GPU_CULL; the first version showed 86 px: when the final map was redrawn whole, the
static map was not moved, fixed, unit case "a whole final map keeps the static map's move"); after turning 0 px; after
700 updates of flying + turning 0 px. A moving cube in the test project (cast shadow on the ground, mid-motion and
after): 0 px. Worst case (everything dirty every frame): GPU 83.9 ms vs 84.0 ms without the cache.
Motion images while moving are not comparable run to run (off vs off: 53k px), hence the stop-and-compare recipe.
Tests: `test_shadow_cache.cpp` (5 cases), test_culling/foliage_cluster/world_scale 160 cases pass.

## Vulkan (MoltenVK, same machine)

`VulkanRenderer::updateShadowCache` / `copyShadowRect` and the view list in `EncodeShadowMap`: the same two arrays
(`m_shadowStaticImage`, scratch layer), `m_shadowLoadPass` (LOAD, from SHADER_READ_ONLY) for a rect or a moving-caster
pass, `vkCmdClearAttachments` for a static rect, `vkCmdCopyImage` for moves and the static→final copy, viewport and
scissor (also the landscape's, `VulkanLandscape::drawDepth(area)`) per rect. `ShadowViewCpu::casters=false` skips the
mesh cull of a moving-caster view; the skinned m_skinCsm draw gets the whole cascades appended to the skin selection.

| Case | GPU p50 off → on |
|---|---|
| Camera still | 68.2 → 38.6 ms |
| Flying (0.05) | 73.7 → 55.1 ms |
| Turning (0.003) | 66.4 → 50.4 ms |

Images: still on/off 9 px > 8 (off/off2 32); after turning 72 (off/off2 45); after flying 20-33 px > 8, 2 > 32 (off
runs among themselves 0-1, cache runs among themselves 0-2). Not stale content: a cache run that redraws every cascade
once 15 frames before the capture gives the same image as the normal cache run (0 px). The difference lies on the top
screen rows (a far rooftop rim, a light glint) and comes from the cache path drawing the same content differently from
the old path (a run with every page dirty every frame differs from off by 12 px); cause not found. Fixed on the way: a
static pass drew the ground with another view's landscape frame (ae8845bd1); the static array lacked SAMPLED usage.

## GL 4.1 (same machine, hidden window: a shown GL window waits on vsync forever while the display sleeps)

Depth blits through two framebuffers (GL 4.1 has no copy-image), rects as viewport + scissor, the cache's rows flipped
(GL rows run up). Frame time (CPU p50, GL has no GPU timer here): still 126 -> 81 ms, flying 150 -> 112 ms. Images: still
1 px > 8, after flying 0 px, after turning 0 px.

## Not verified / limits

* No landscape with relief was at hand (Catania is flat): the landscape path is checked on Präsi's ground only.
* HE_CLUSTER_LOD=1 (opt-in): the shadow cluster cut follows the camera and is not tracked, so the cache is off under
  that flag (`shortcut:` in EncodeShadowMap) until stage A2.

## Handoff

Next steps, in order:
1. Stage A2: camera-independent shadow LOD (cluster cut by cascade texel size, foliage level per cascade from a
   cascade-constant distance), then nothing camera-dependent is left in the static map.
2. (done) Vulkan port.
3. (done) GL 4.1.
4. PC backends (D3D11/D3D12/GL 4.5) and Vulkan with validation on a real driver: Hive step 20, running on NN-WS03.
