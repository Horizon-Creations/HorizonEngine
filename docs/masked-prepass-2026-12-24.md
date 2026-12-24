# The camera's pre-passes see the holes of Masked materials (2026-12-24)

Round every tuft of grass and every leaf card stood a faint box. Three passes draw the scene from the camera before it is
shaded, and what they store decides the light of each pixel: the GI pre-pass (where the sun and lamp rays start), SSAO's
position pre-pass and the three-target reflection pre-pass that replaces it when screen-space reflections are on. They drew
whole meshes with a plain fragment. The see-through part of a card stored the CARD's position and normal, so the ground, the
clouds or the leaves behind it got the card's sun shadow, occlusion and reflection, cut off along the card's straight edges.

| Setting | What drew the boxes |
|---|---|
| GI on | the ray-traced sun and lamp mask (`GIShadow`); SSAO does not run then |
| GI off, SSAO on | the occlusion, the strongest boxes |
| Vulkan, forward path | decals too: painted across the card's holes |

## What was done

The shadow pass could do it already (`docs/shadow-casters-masked-2026-12-22.md`): a Masked part of a mesh is drawn with the
material's own G-buffer fragment, cut off behind its `discard`. `MaterialShaderLibrary::maskedDepthFragment` takes the pass
now (`MaskedPass`) and writes that pass's outputs behind the mask, the same values as its plain fragment.

- D3D11, D3D12, OpenGL walk draw calls, which name material, section and parameters: one question per draw.
- Vulkan, Metal walk objects in runs: `RenderObject::prepassCaster` names the holes of the DRAWN mesh. It is not
  `shadowCaster`: grass without a shadow has holes too, and a shadow stand-in is another mesh.
- The view matrix rides in the U block's `model`, which the instanced vertex does not use. So wind in the vertices and masks
  that read the world position stay right (`view * model` as the instance matrix would have broken both).
- Solid meshes keep their plain pipeline and their one instanced draw.

Other passes: Vulkan's decal depth pre-pass had the same mistake and is fixed; the occlusion culler skipped Masked parts already;
OpenGL's and Metal's deferred SSAO reads the G-buffer's depth and never had it.

`HE_MASKED_PREPASS=0` draws the cards whole again (the A/B), read once.

## Numbers

Sturmwerft, a meadow, 2400x1350, Vulkan, deferred, GI + SSR + DLSS, RTX 4070; six interleaved pairs of 400 frames, medians in ms:

| | solid | masked | paired difference |
|---|---|---|---|
| frame | 10.95 | 11.00 | +0.10 (-0.08 .. +0.58) |
| GPU | 10.87 | 10.94 | +0.12 |
| reflection pre-pass ("SSAO") | 0.82 | 0.96 | +0.14 in every pair |
| `GIShadow` (GI pre-pass and rays) | 1.35 | 1.27 | -0.06 |

Under a tree, the screen full of leaves: GPU 10.87 to 11.03, +0.16 (median of ten pairs, -0.17 .. +0.34); of the passes only the
reflection pre-pass rises in every pair, by 0.05. The `Shadow` timer jumps between 0.64 and 0.83 from run to run by itself.

One setting pays more: GI OFF with the ray-traced reflections ON. Under the tree `GIRefl` takes 7.0 instead of 5.0 there and the
GPU 14.2 instead of 12.2 (four pairs, +1.8 .. +2.1). With GI on that pass takes 0.8 with and without the masks. Why it is so dear
without GI, and why it rises, was not looked into; likely every pixel behind a hole sends its own ray now.

Start on Vulkan: two pipelines more (one per pass for all leaf and grass materials of the game, they share one graph), built in
the first frame, behind the loading picture. Warm +3 ms of 2.3 s (4 pairs, noise 100). First start ever: the first frame comes
0.2 s later, frame 200 at the same time (3 pairs). No later hitch. D3D12, first start ever: the two take 0.13 s of some 15 s, the
first frame came -1.1, -0.8, +0.2 and +0.2 s later (4 pairs on a quiet machine; two pairs beside other games said +3.9 and +8.5).
Not measured: the frame time on the other backends.

Ten consecutive frames with a fixed time step, mean second difference (0..255), masked / solid: meadow 0.19 / 0.21, under a tree
0.12 / 0.11, a slope 0.19 / 0.18. In a slow turn (6 degrees a second) 9.0 / 10.3, 12.3 / 12.2, 9.4 / 9.8.

Slots: these draws come out of the graph materials' ring, 52 more a frame in that view. It held 1024 for everything, and a
forward frame of that level needs 1061 without them: the HUD's last quads were missing before and all of them would have been.
It holds 2048 now on Vulkan and D3D12, of which the passes before the scene may take half.

## Handoff

- **Topic / step:** boxes round the grass, single step
- **Branch / commit:** `claude/masked-prepass`, cut from `claude/game-next` 8cee6d39b (pushed: no)
- **Done:** see above
- **Files a reader must open:** `MaterialShaderLibrary.cpp` (`maskedTail`, `maskedDepthFragment`), `RenderExtractor.cpp`
  (`resolveShadowCasters`), `VulkanRenderer.cpp` (`shadowMaterial`, `drawMaskedDepth`, `drawBatchParts`), `D3D12Renderer.cpp`
  (`keepMasked`, `drawMaskedDraws`), `D3D11Renderer.cpp` (`drawMaskedPrepass`), `OpenGLRenderer.cpp` (`DrawMaskedPrepass`),
  `MetalRenderer.mm` (`EncodeBatchParts`)
- **Verified:** Sturmwerft on / off: Vulkan at five places, D3D12, D3D11 and OpenGL at two (a tree with GI, the meadow with SSAO),
  software rays (`HE_GI_FORCE_SW=1`, Vulkan and D3D12) at the tree, the forward path on Vulkan and OpenGL; the editor with three
  cards before a wall (checker mask; the same with wind; one cut away whole by an entity's parameter) and a decal, all four
  backends, GI and forward; Vulkan validation and D3D12 debug layer: nothing the engine before did not say (D3D11 has pictures
  only). All of he_tests (7084 cases). Clang takes the changed .cpp files. The game's pictures on D3D12, D3D11 and OpenGL and the
  flicker numbers are from the engine before the last fix (de3543cd5), the card scene on all four and the timings from after it
- **Not verified:** Metal, not even compiled; foliage clusters with a Masked material on screen (`test_foliage_cluster` holds
  their holes and runs); lamp shadows in the GI mask were not looked at by themselves
- **Decisions taken:** the mask is read at this pass's own mip. One mip finer in the half-resolution GI pass changed nothing to see
- **Known rest, new to see:** the ray-traced mask has half the resolution and is read bilinearly, so a shaded leaf in front of a
  sunlit background has a dotted light line one to two pixels wide, as solid silhouettes have. Under a tree 0.19 % of the pixels,
  25 of 255 brighter than their surroundings; over ten still frames they vary by 0.4 (0.1 before). A lookup that weighs depth
  should end it (not tried): the built-in scene shaders and `heLitP` read it
- **Seen on the way, not done:** TAA velocity on D3D11, OpenGL and Metal draws cards whole, so what is behind their holes gets the
  card's motion (Vulkan and D3D12 measure still objects from the depth, a MOVING card is wrong there too); solid meshes with
  moving vertices are drawn unmoved in all these passes; figures are in none of them
- **Traps:** "GI on minus GI off" is no witness for the GI boxes: with GI off SSAO draws boxes of its own. Compare the switch.
  The probes' tint differs from run to run in the shade. `test_foliage_cluster` counts source text
- **Next steps:** 1. compile and look at it on a Mac. 2. `GIRefl` with GI off: why 5 to 7 ms. 3. static velocity from the depth on
  D3D11, OpenGL and Metal.
