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
  invalidation, landscape uploads/table changes/generation, world, GPU-cull switch) that redraws everything.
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

Images (HE_SKY_TIME=30, same frame): still on/off 2 px > 8; after flying 200 updates and stopping 86 px > 8 (dots
on one shadow edge; with the shift copy disabled 0 px, so it is float rounding of a moved projection, not lost
content); after turning 0 px; after 700 updates of flying + turning with reversals 0 px (does not accumulate).
Motion images while moving are not comparable run to run (off vs off: 53k px), hence the stop-and-compare recipe.
Tests: `test_shadow_cache.cpp` (5 cases), test_culling/foliage_cluster/world_scale 160 cases pass.

## Not verified / limits

* Landscape patch LOD follows the camera; a kept static page keeps the level it was drawn with until redrawn
  (`shortcut:` comment in UpdateShadowCache). No difference seen in Präsi.
* HE_CLUSTER_LOD=1 (opt-in): the shadow cluster cut follows the camera too and is not tracked yet (stage A2).
* Vulkan and GL 4.1 still draw every cascade every frame.

## Handoff

Next steps, in order:
1. Stage A2: camera-independent shadow LOD (cluster cut by cascade texel size, foliage level per cascade from a
   cascade-constant distance), then nothing camera-dependent is left in the static map.
2. Vulkan port: same two-array scheme in `VulkanRenderer.cpp` (shadow pass ~ the m_shadowPass block; barriers as in
   76d02fc13), `vkCmdCopyImage` for shift and static→final copy, crop vp + viewport/scissor per rect.
3. GL 4.1: glCopyImageSubData is 4.3; use glBlitFramebuffer on depth (layers via glFramebufferTextureLayer).
4. PC backends (D3D11/D3D12/GL 4.5): note as gap in Hive step 20.
