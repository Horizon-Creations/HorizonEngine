# Foliage with several materials, and tree cards under ray-traced sun shadows

Two faults seen while building a game with forests on a tile landscape (D3D12 and Vulkan, deferred, GI on).

## 1. A tree without a layer material was grey-blue

`FoliageExtract.cpp` put only the layer's material on its clusters. With none, the draw carried a null material: the
backends then shade with the built-in shader and the mesh's own texture, one for bark and leaves, and no material graph runs.

A level whose material neither it nor the layer names now takes the mesh's own materials by the rules of an entity
(`HE::meshOwnMaterials` in `RenderExtractor.cpp`, over `resolveEntitySlots`):

- several sections: `RenderObject::sections`, so `GeometryPass` makes one instanced draw per section over the same plants
- one section: that section's material on the whole draw (a null material would still miss the graph)
- a slot that names no material falls back to the slot of the layer's own mesh, as an entity's detail level does

Unchanged: a layer material replaces every section, and a level without a material takes the layer's.
Looked up once per mesh and extract (a tile landscape has one component per tile and layer), and part of the replay key,
so a material that arrives late shows up under a standing camera.

## 2. A tree card stood in a box

**Not a foliage fault and not a missing mask in the picture.** The card was cut out; the box was in the ray-traced *sun shadow mask*.
Same view, same editor: GI off = no boxes, GI on = boxes. An entity with the same card has them too. Two causes in the GI pre-pass
(position and normal of what the camera sees, where the shadow rays start):

1. It drew Masked surfaces solid, so the mask held the card's answer for its whole rectangle, also where the picture shows the ground
   or another tree behind it (an open point of `gi-rendering-gaps-2026-12-22.md`).
2. It wrote the triangle's normal. The shadow kernel answers "dark" without a ray for a surface that faces away from the sun
   (`dot(N, L) <= 0`), so every plane of a crossed card that does was dark, although its graph lights it with an upward normal.

Foliage clusters are in no ray tracing scene: no ray hits them, their dark boxes came from 2 spread over the rectangle by 1. An entity's
card is in it and shades itself as well; that stays (a tree has a dark side), tree-shaped now.

D3D12 and Vulkan now draw Masked surfaces there with the material's own mask, and behind it the position and the normal **the
material shades with** (`MaterialShaderLibrary::maskedDepthFragment`, `MaskedPass::GiGBuffer`, on every backend since `masked-prepass-2026-12-24.md`: the G-buffer fragment up to its `heN`).
`HE_MASKED_SHADOWS=0` is the A/B, as for the shadow maps.

## Measured

RTX 4070, hidden editor, deferred, a forest of several thousand trees (`SM_Tree_Fir_A` LOD4, card from 100 m), quiet machine, three
interleaved pairs, medians in ms. Old build: D3D12 the same editor with the base commit's `HorizonRendering.dll`, Vulkan a whole editor
of 23.12. (its header changed, so the DLL alone could not be swapped).

| layer | backend | GI | frame old | new | paired | GI passes old | new |
|---|---|---|---|---|---|---|---|
| no material | D3D12 | on | 5.10 | 5.05 | -0.04 | 1.04 | 0.96 |
| materials set | D3D12 | on | 4.91 | 4.79 | -0.13 | 0.95 | 0.81 |
| no material | Vulkan | on | 6.88 | 6.71 | -0.17 | 1.28 | 1.29 |
| materials set | Vulkan | on | 6.64 | 6.48 | -0.16 | 1.29 | 1.15 |
| no material | D3D12 | off | 4.14 | 4.19 | +0.04 | - | - |

The foliage extract of a layer without a material costs 0.04 to 0.14 ms more CPU (the section lists on every cluster); with a
material it is unchanged.

## Handoff

- **Topic / step:** foliage materials per section, Masked surfaces in the GI pre-pass; single step
- **Branch / commit:** `claude/happy-burnell-bd1a78`, based on `release/0.9.0` 3837780c3 (pull request into `release/0.9.0`)
- **Done:** see above
- **Files a reader must open:** `FoliageExtract.cpp` (`OwnMaterialCache`, `levelsOf`, `addToKey`), `RenderExtractor.cpp`
  (`meshOwnMaterials`), `MaterialShaderLibrary.cpp` (`maskedDepthFragment`), `D3D12Renderer.cpp` (`runGiShadow`, `shadowMaterial`),
  `VulkanRenderer.cpp` (`runGi`, `shadowMaterial`)
- **Verified:** he_tests 7014 of 7014 (22 skipped); the three new foliage cases fail with the material lookup switched off. D3D12 on WARP
  (software) in a copy of the game that showed the faults, same view, old and new editor: trees and cards of a layer without a material
  have their colours, the boxes are gone with a card material and with none. Three entities on a floor (card with its two sections, card
  under one material, tree): rectangles before, tree shapes after, no speckle where a card's ray starts in its own plane
  On an RTX 4070 the same three entities and a forest with and without materials on D3D12 and Vulkan: boxes and grey trees gone, no
  message from the D3D12 debug layer or Vulkan's validation. Instancing holds: a forest of thousands of trees without a layer material is
  27 draws a frame on D3D12 (25 before), on Vulkan three more than before at the same frame
- **Not verified:** an exported game at all. One in the FORWARD path: a baked material has no instanced twin there, so a batch is drawn plant by plant and at
  most 1024 graph draws fit a frame. That held for layers with a graph material before; a layer without one used the built-in instanced
  draw and now has the same limit
- **Decisions taken:** the normal of the material, not of the triangle, for Masked surfaces only (solid meshes keep theirs)
- **Pending, not done:** D3D11, OpenGL and Metal still draw Masked surfaces solid in their GI pre-pass (the same fault there);
  the SSAO position pre-pass draws them solid (D3D12 for certain); an ENTITY whose mesh has one section and no `MaterialComponent`
  still draws without its material's graph; Vulkan's `draws` counter grows every frame with a tile landscape in view (about 90 a frame here,
  the old build too), so compare it at the same frame only
- **Traps:** `HE_D3D_ADAPTER=1414` runs D3D12 on WARP (no GPU needed; GI then needs `HE_GI_FORCE_SW=1` and reflections off). A scene
  with a `terrain` component is converted to a tile landscape on opening and everything moves by half its size. Camera angles in
  `Saved/EditorView.json` are radians.
- **Next steps:** 1. the same pre-pass in D3D11 and OpenGL (`shadowMaterial` / `drawMaskedDepth` are there), then Metal on a Mac.
