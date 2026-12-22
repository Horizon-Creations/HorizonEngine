# Skinned meshes cast shadows

Animated characters now cast into the sun's cascades and into the local (point / spot) shadow atlas, in the pose of the
frame being drawn, on every backend. `SkeletalMeshComponent::castsShadow` switches it per entity.

## What was wrong

1. The shadow passes of all five backends draw what `FrameCull::prepareShadowViews` prepares, and that reads
   `RenderWorld::objects` only.
2. `castsShadow` never left the component: `extractSkinnedMeshes` copied `receivesShadow` and not this one, so the
   inspector's checkbox did nothing.
3. Vulkan and Metal left the shadow pass early when no *static* mesh was in the scene.

`ShadowPass::execute` (`RenderPass.cpp`) is not the place: GL, D3D11 and D3D12 switch its recording off
(`setRecordDraws(false)`), Vulkan and Metal encode their shadows outside the graph. It is unchanged.

## What changed

* `RenderExtractor.cpp:1627` copies the flag.
* Each backend draws the casters at the end of a depth layer, after the static meshes and before the landscape. The vertex
  shader is the scene's own skinned one with no pixel shader (GL: with the empty depth fragment shader), so there is no new
  shader file and the shadow's pose cannot drift from the drawn one. Same caster bias as the static meshes.
* The whole index buffer in one draw, alpha masks ignored: hair cards and lashes cast as solid cards. Static casters did
  the same when this was written; since the release's masked shadows (docs/gi-rendering-gaps-2026-12-22.md) they cut holes.
* The entity a local light sits on casts nothing into that light's own layers, as for static meshes.
* **Palettes on D3D12 and Vulkan:** the bones ring is twice as long (256 more slots, +2 MB per frame in flight). The upper
  half belongs to the shadow pass, one slot per casting character, shared by all its depth views. The skinned pass counts
  its slots from 0 again and spends one per *section*, so with a shared range it would overwrite the shadow's palettes
  before the GPU reads them. One character alone would not show that; two do.

## Handoff

- **Topic / step:** skinned shadow casters, single step (follow-up of docs/skinned-graph-materials-2026-12-22.md, no Hive topic)
- **Branch / commit:** claude/skinned-shadows, worktree F:\hwshadow: 5bb74638b on fdeb25751, then release/0.9.0 (647e8563e) merged in (pushed: no)
- **Done:** a posed character throws a matching shadow from the sun, a point light and a spot light; with Casts Shadow off
  it throws none.
- **Files touched:** src/HE_Rendering/src/RenderExtractor.cpp:1627; under src/HE_Rendering/src/Backends/:
  OpenGL/OpenGLRenderer.cpp:4977 (program), :13999 (draw); D3D11/D3D11Renderer.cpp:9233;
  D3D12/D3D12Renderer.cpp:12207 (PSO), :15015 (palettes), :15135 (draw); Vulkan/VulkanRenderer.cpp:21074 (pipeline),
  :11104 (palettes), :11184 (draw); Metal/MetalRenderer.mm:8896 (pipeline), :9140 (palettes), :9336 (draw);
  tests/test_culling.cpp (the flag reaches the render world), tests/test_foliage_cluster.cpp (comment)
- **Verified (NN-WS03, RTX 4070; GL, Vulkan, D3D11, D3D12, backend name read back from each capture):** against a build of
  fdeb25751, `scene_screenshot`, 1100 x 640, difference = largest channel, of 255.
  - static scene (mesh + cube on a ground), sun and point + spot: 0 differing pixels on all four.
  - static copy against skinned character in the same place, on a ground: mean 1.07-1.50 before, 0.036-0.062 now; pixels
    off by more than 8 went from 9 250-17 371 to 145-734.
  - three characters in one frame (posed, bind pose, posed with Casts Shadow off; 19 section draws): the first two each have
    the shadow of their own pose (the ring case above).
  - Casts Shadow off, next to a caster in the same pose in the same cone: no shadow.
  - no static mesh in the scene: static copy against skinned 0.019-0.048 (self-shadow, the early return).
  - Vulkan validation and the D3D12 debug layer were on: no message that the old build does not give too.
  - the editor's main viewport, deferred + TAA (`HE_DUMP_*`; GL has no deferred line in its log): characters cast there too.
  - ctest before the merge, 421 tests: 420 passed. `test_input_gamepad` fails on this machine without the change too (a
    real pad is plugged in).
  - **after merging release/0.9.0 (647e8563e), captured again:** same pictures. Static scene against the old build: 0 pixels
    differ with `HE_MASKED_SHADOWS=0`, 32-58 with the release's masked shadows on (the static copy's hair). Static copy
    against skinned: mean 0.046-0.075, 442-1 086 pixels off by more than 8: the character's hair still casts solid.
    ctest, 423 tests: 422 passed, `test_input_gamepad` as before.
- **Not verified:** Metal is written and not compiled (no Mac here); the macOS CI job does that, a picture needs a Mac. An
  exported game was not run (same shadow pass, no new shader file to pack). A clip was held at one pose for the captures;
  a playing one was not looked at. That its shadow is the drawn frame's pose follows from the code: shadow and scene pass
  read the same `m_renderWorld.skinnedObjects` of the same walk. GPU cost was not measured.
- **Decisions taken:** casters are not culled per depth view. Their `worldBounds` is a unit cube at the entity, not the
  pose, and culling with it would drop shadows. The scene pass does not cull them either. Marked `shortcut:` in the code.
  The cascade fit is unchanged, so static scenes stay identical: its scene box still comes from `objects` only, and a
  character far outside it towards the sun can be clipped out of a cascade.
- **Pending:** **with ray-traced GI on, characters still cast no SUN shadow**: the ray mask replaces the cascades, and its BVH
  holds static meshes only (captured on all four backends: static copy and cube cast, characters do not). GI is off by
  default. Point / spot shadows keep their raster map beside the mask on GL, D3D and Vulkan (`min`); Metal leaves out the maps of
  the lights the mask covers, so there characters lose those too (both read from the code). Fixing it means either skinned
  BLAS updates or a raster map of the skinned casters combined into the mask, or the rigid per-bone pieces the reflections
  already use (`GiMirrorObjects`). **Masked materials on characters** cast solid: the skinned twin of
  `resolveMaskedDepthShaders` is missing.
- **Traps:** test_foliage_cluster scans the renderer sources: a line with `!obj.castsShadow` must also test `isCluster()`. The
  skinned loops call their variable `skinned`. `scene_screenshot` ignores the GI setting (use `HE_DUMP_GI=1`). `scene_create`
  refuses while the open scene is dirty and the old scene stays open; destroy the entities instead
  (F:\hwshadowx\cap.py does). he_tests with -j 24 runs this machine out of memory next to another build; -j 12 works.
- **Next steps:** 1. push, let macOS CI compile Metal.  2. look at a character on a Mac.  3. the GI mask.
