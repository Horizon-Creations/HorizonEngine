# Vegetation generator: trunk and branch mesh

`HE::buildVegetationMesh(species)` (`buildVegetationWood` until step 4 added the cards) (`src/HE_Tools/src/VegetationGen/VegetationMesh.h`) turns a
species into a `StaticMeshAsset` holding trunk and branches. Three stages in `VegetationMesh.cpp`:

1. `planDetail` counts the triangles from the species alone and, while they exceed
   `maxWoodTriangles`, makes the costliest level coarser: rings, then sides, then branches per parent.
   Nothing is built before it fits (a species file may ask for 64^3 twigs).
2. `growStems` grows arcs of constant curvature level by level from `std::mt19937(seed)`.
3. `addStem` writes one tapered tube per stem. Branches end in a point, the trunk in a flat cap.

Sides halve per level (tree: 7, 4, 3). Presets: tree 665 triangles / 675 vertices, bush 391 / 449.

## Handoff

- **Topic / step:** 363 vegetation generator, step 3 (trunk and branches)
- **Branch:** `claude/vegetation-generator-season-material-defaults` (pushed: yes)
- **Done:** a species with a trunk gives a deterministic wood mesh inside its triangle budget. Grass and fern give an empty mesh.
- **Files touched:** `src/HE_Tools/src/VegetationGen/VegetationMesh.{h,cpp}` (new), `VegetationSpecies.{h,cpp}` (field `maxWoodTriangles`, tree preset), `tests/test_vegetation_mesh.cpp` (new)
- **Verified:** Windows, MSVC Release. `test_vegetation_*`: 11 cases / 164 assertions (same seed same arrays, budget incl. the largest legal species, unit normals, UV area, winding, `.hasset` round trip). Full ctest 421/422 before the last fix; the one red, `sdk_example_project`, had no MSVC environment in that shell and passes with it. After the fix only the vegetation tests and that one were rerun, nothing else uses this code. Shapes looked at in a Blender render.
- **Not verified:** Debug, GCC/Clang (CI started after the push), the engine's own renderer.
- **Decisions taken:**
  - The species had no budget, so `maxWoodTriangles` is new (64..1000000, default 1000). It covers wood only; `leafCards` is the leaves' budget. File version stays 1.
  - Same bytes are claimed per platform only: `sin`/`cos` may differ in the last bit across compilers.
  - UVs: u 0..1 around the stem, v along it in units of the base circumference (tiles past 1).
  - A branch's `length` share is a maximum: branches get shorter towards the parent's tip.
  - A stem that bends more than 90 degrees keeps at least 2 rings; a half turn in one ring is flat.
  - Tree preset: `trunkTaper` 0.6 -> 0.9, 9 longer branches instead of 7. It looked like a sawn-off pole.
- **Pending:** the trunk's foot is at y = 0 with an open base; `MeshGen`'s stump and bunches are sunk 2-6 cm. On a slope the gap may show.
- **Traps:**
  - Do not make LODs by lowering `maxWoodTriangles`: once branch counts drop, the branches rearrange and the plant pops. Leave out the deepest level, or lower rings and sides at the same counts.
  - One material per species: v tiles, so bark cannot sit in an ordinary atlas cell. A vertical strip works (bark in one u range, leaves in the other, wrap in v only); the leaf step then remaps the wood's u.
  - ctest needs the vcvars environment for `sdk_example_project`.
- **Next steps:** 1. Leaf cards on the stems of the deepest level: `growStems` already returns them (file-local, same .cpp); append after the wood so it stays one contiguous index range. 2. LODs as above.
