# Vegetation generator: leaf and ground cards

`HE::buildVegetationMesh(species)` (`src/HE_Tools/src/VegetationGen/VegetationMesh.h`) replaces
`buildVegetationWood`: the whole plant as one index range, first the wood, then exactly `leafCards`
quads. The comment in the header is the contract for the material.

- `leafCards()` puts the cards on the deepest level that has stems (the trunk when there are no branches).
- `groundCards()` is the plant without a stem: crossed pairs; for a fern leaning fronds around one foot.

| Preset | Triangles | Vertices | Cards |
|---|---|---|---|
| Broadleaf Tree | 1105 | 1555 | 220 |
| Bush | 631 | 929 | 120 |
| Grass | 12 | 24 | 6 |
| Fern | 18 | 36 | 9 |

## Card data

A static mesh has position, normal and one UV set: no vertex colour, no second UV. The data therefore
sits in the whole part of the UV, as in the engine's particle bands (`particleBandUv`, `RenderWorld.h`),
and the existing **Particle** material node reads it:

| Pin | Wood | Card |
|---|---|---|
| Quad UV | bark UV (v tiles) | 0..1 over the quad, v 0 at the root |
| Seed | 0 | random value of the card, 1/64 .. 1 |
| Alpha | meaningless | `floor` / 16 = branch phase, `fract` = height of the card's top over the plant's |

The whole part must be the same on all four corners, or the interpolated UV would run through other
cells. So the height is one value per card. Per vertex: Wind Sway's Bend Height reads the object-space
y; on a card that stands on the ground it is `fract(Alpha) * v`.

## Handoff

- **Topic / step:** 363 vegetation generator, step 4 (leaf cards and grass)
- **Branch:** `claude/vegetation-generator-season-material-defaults` (pushed: yes)
- **Done:** all four presets give a complete plant mesh inside the wood and the card budget, with random value, phase and height per card.
- **Files touched:** `src/HE_Tools/src/VegetationGen/VegetationMesh.{h,cpp}`, `VegetationSpecies.{h,cpp}` (grass preset, comment), `tests/test_vegetation_mesh.cpp`
- **Verified:** Windows, MSVC Release. Full ctest 422/422; after it one edge case was added to the test file and the vegetation tests rerun: 17 cases / 3571 assertions. All presets looked at in a Blender render at density 1 and 0.4.
- **Not verified:** Debug, GCC/Clang, the engine's own renderer and the Particle node on this mesh (the tests decode with the node's formula; the picture is a Blender render with stand-in leaf masks).
- **Decisions taken:**
  - Data in the UV instead of vertex colour or UV2: those would change the mesh format and all five backends.
  - Seed 0 marks the wood, so one material can tell bark from leaves without a split atlas.
  - The random value is spread evenly over the cards, not drawn: with 6 or 9 cards a drawn one left no grass at density 0.4.
  - One quad per card: the backends cull nothing. Normals follow the foliage (out of the crown, up on the ground), not the quad.
  - Grass preset 14 cards of 3 cm -> 6 cards of 35 cm: a card is a tuft, its mask must show several blades.
- **Traps:**
  - Alpha and Seed mean the particle's fade and seed in the node's own help text; here they mean the table above.
  - Mask everything read from Alpha with `Seed > 0`: on wood it is garbage.
  - The UV node returns the packed UV. Leaf shapes must use Quad UV.
- **Pending:** ground cards stand at y = 0; on a slope the lower corner shows a gap (as the trunk's foot, step 3).
- **Next steps:** 1. Material (start from `seasonLeavesMaterial()` in `MatGen/main.cpp`): keep a card with `Seed <= density` instead of its holes; tint by Seed; Wind Sway for the plant plus a flutter by phase. 2. LODs: card i depends on i only, so a smaller `leafCards` keeps the first ones in place (they stay on the deepest level: leaving that level out moves them).
