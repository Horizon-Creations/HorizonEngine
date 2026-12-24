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

Frame, GPU and start time: not measured yet.

Flicker, ten consecutive frames with a fixed time step, mean second difference (0..255): meadow 0.19 new, 0.21 old; under a tree
0.12 and 0.11; a slope 0.19 and 0.18. In a slow turn (6 degrees a second) 9.0 and 10.3, 12.3 and 12.2, 9.4 and 9.8.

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
- **Verified:** Sturmwerft at five places, on / off, Vulkan and D3D12 (both also `HE_GI_FORCE_SW=1`), D3D11, OpenGL, deferred
  and (Vulkan, OpenGL) forward; the editor with three cards before a wall (checker mask; the same with wind; one cut away whole
  by an entity's parameter) and a decal, all four backends, GI and forward; Vulkan validation and D3D12 debug layer: nothing
  the engine before did not say. All of he_tests except `test_input_gamepad` (a real controller was plugged in)
- **Not verified:** Metal, not even compiled; foliage clusters with a Masked material on screen (`test_foliage_cluster` holds
  their holes and runs); lamp shadows in the GI mask were not looked at by themselves
- **Decisions taken:** the mask is read at this pass's own mip. One mip finer in the half-resolution GI pass changed nothing to see
- **Known rest:** the ray-traced mask has half the resolution and is read bilinearly, so a shaded leaf in front of a sunlit
  background has a light line one to two pixels wide, as every solid silhouette has. It does not flicker
- **Seen on the way, not done:** TAA velocity on D3D11, OpenGL and Metal draws cards whole, so what is behind their holes gets the
  card's motion (Vulkan and D3D12 measure still objects from the depth, a MOVING card is wrong there too); solid meshes with
  moving vertices are drawn unmoved in all these passes; figures are in none of them
- **Traps:** "GI on minus GI off" is no witness for the GI boxes: with GI off SSAO draws boxes of its own. Compare the switch.
  The probes' tint differs from run to run in the shade. `test_foliage_cluster` counts source text
- **Next steps:** 1. compile and look at it on a Mac. 2. static velocity from the depth on D3D11, OpenGL and Metal.
