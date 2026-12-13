# GPU-driven step 17: large worlds (floating origin with the GPU-driven path)

Topic 384, step 17. Mac backends only (Metal, Vulkan via MoltenVK, GL 4.1); D3D gaps are in Hive step 20 (post 3332).

## What a floating-origin shift does now

`HE::shiftWorldOrigin` moves every entity by the shift and sets `RenderWorld::worldOrigin`. Everything the renderer
kept from last frame either does not depend on the origin or is rebased:

| Kept state | Before | Now |
|---|---|---|
| Sky, clouds | camera-local: clouds jumped 1000 m | `SkyFrameInputs::worldOrigin`, clouds absolute (`SkyFrameParams.cpp`) |
| Cloud shadow map (Metal, GL) | region snapped in local coords | `HE::cloudShadowRegion`: snapped absolute, map does not move |
| Shadow cache | every caster "moved": full redraw, +7 ms GPU | `begin(..., origin)` rebases the kept view-proj; `samePlace` with tolerance; `markWas` puts last frame's boxes at their new numbers |
| Cascade texel snap | local snap: cascades swam after a shift | snap fraction from `dot(origin, axis)` (`RenderExtractor.cpp`, `cascadeTexelSnapOffset`) |
| Trails | 1.4 ms copy of every page + everything "changed" | `TrailField` cell origin, O(1); clipmap in absolute texels |
| GPU cull buckets + Hi-Z (Metal, Vulkan) | rebuilt (every object dirty), Hi-Z history reset | kept: `GpuSceneMirror::drawVersion` (`HE::drawSignature` hashes all but the transform) |
| GPU scene `prevWorld` | velocity of the whole shift on the shift frame | rebased by the shift (`GpuScene.cpp` `writeSlot`) |

## Measurements (exported game, `HE_GAME_SHIFT_AT=900`, camera still, 1000 m shift)

Precision (Metal, 1000 km from the origin, floating origin on vs. a scene at the origin): 2975 px > 2 / 98 px > 32 of
2 M; with the floating origin off: 18895 / 1703.

Shift frame, `x17_many` (3006 entities): no GPU spike any more (was +7 ms on frame i+2). CPU work on the shift frame
vs. the median: Metal 3.47 vs 2.10 ms (+1.4; was +1.9 before the bucket fix), Vulkan 5.15 vs 4.31 ms (+0.8), GL no
measurable excess. What is left is the O(n) part every shift needs: transforms of every entity, the extract, the
GPU-scene upload (430 KB). Image after the shift vs. no shift, same frame: Metal 63 px > 2 (3 > 32), Vulkan 309 of
3.7 M (9), GL 40 (1), constant from frame 901 to 960. Looked at: silhouette pixels only (rasterisation of positions
that differ in the last float bit), no shadow or cloud change.

30 000 entities (`x17_m30k`): shift frame 8.24 ms CPU vs median 3.36 (+4.9; first try +11: the bucket signatures were
hashed byte by byte, twice; now once per walk in `GpuSceneMirror::drawVersion`, eight bytes a step). Left: transforms
1.9, extract 1.8, GPU scene 2.7 (upload + signatures), the shift itself 1.1: linear, about 0.16 us per entity. GPU flat
(8.1 ms). Image after vs. no shift: 70 px > 2 (4 > 32). `HE_GPU_CULL_VERIFY=1` with a shift: no stale bucket list.

With TAA, motion blur and SSR on (`AntiAliasing=3`, `MotionBlurEnabled`, `SSREnabled` in the config's CustomConfig), the
first version showed a one-frame streak (Metal 102 534 px > 2, 5 846 > 32): the reprojection matrices of SSR, GI, fog and
motion blur took the shift as a camera jump, and Metal's velocity had no origin handling. `HE::ReprojectionOrigin`
(`TemporalAA.h`) rebases them once per walk on all three backends; Metal's velocity uses `prevHere` like Vulkan/GL. After:
Metal 14 px at frame 901 (103 at 960, TAA noise), Vulkan 123 of 3.7 M, none > 32.

Landscape + foliage + cloud shadows (`pfol` without slides, Cam6, landscape pack copied next to the game): Metal 30 px at
901, Vulkan 30, none > 32; no CPU or GPU excess on the shift frame.

## Found on the way

* 30 000 cluster spheres beside one 5000-cluster mesh: the cluster LOD list (1 M entries) was scaled down evenly and the
  near mesh drew with holes (531 clusters overflowed). `ClusterTables::build` now water-fills the slots: overflow 0.
* With `HE_CLUSTER_STREAM=0` paged DAGs draw as plain meshes (by design, 16d): 30 000 of them cost 706 ms GPU per
  frame. `HE_CLUSTER_LOD=0` on the same scene hung a frame capture (GPU wait never returned). Debug switches only;
  the default path runs at 7.8 ms GPU.

## Handoff

- **Topic / step:** 384, step 17 (Große Welten); step 18 next.
- **Branch / commit:** `claude/project-thread-m36wtj` @ the commit with this doc (pushed).
- **Done:** an origin shift is invisible on Metal, Vulkan and GL 4.1 (sky, cloud shadows, sun shadows, trails, GPU
  cull) and costs only the per-entity transform work.
- **Files touched:** `SkyFrameParams.{h,cpp}` (`cloudShadowRegion`), `ShadowCache.{h,cpp}` (`begin` origin, `cameraMoved`,
  `markWas`), `RenderExtractor.cpp` (absolute cascade snap), `TrailField/TrailClipmap/TrailSystem` (cell origin),
  `GpuScene.{h,cpp}` (`drawSignature`, `drawVersion`, prevWorld rebase), `ClusterArena.cpp` (water-fill),
  `FloatingOrigin.cpp` (profile scope, trail translate), `GameApplication.cpp` (`HE_GAME_SHIFT_AT`, `HE_GAME_CAMTRAVEL`).
- **Verified:** he_tests `test_shadow_cache` (shift test fails without `markWas`), `test_trail_field`, `test_world_scale`,
  `test_sky_shader`, `test_gpu_scene` (shift keeps signatures, prevWorld rebased), `test_cluster_build` (water-fill);
  exported-game witnesses above, frames looked at.
- **Not verified:** D3D11/D3D12 (Hive step 20, post 3332); a trodden trail in a picture across a shift (the witness scene
  has no walker; covered by the trail tests); motion blur on GL in a picture.
- **Decisions taken:** no per-instance anchors in the GPU scene: the shift upload is 430 KB at 3006 entities, 0.2 ms.
- **Traps:** an exported game takes its graphics from `data/config.json` (or `$HE_CONFIG_DIR`) CustomConfig, not from
  `Config/ProjectSettings.json`; the reach export leaves the landscape pack `.hlp` out (copy it beside the game); `HE_GAME_CAMTRAVEL` must move by the delta (an absolute set fought the floating origin); a "1 cm" scene-file
  move at 1000 km is below the float step (void comparison); GL hidden runs need a current build (swap interval 0).
- **Next steps:** 1. step 18: debug views, quality tiers, editor import with cluster build, MCP counters, fallback docs,
  final measurement.
