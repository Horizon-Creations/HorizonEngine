# Vegetation generator: LOD chain

`HE::buildVegetationLods(species, lod0, meshes)` (`src/HE_Tools/src/VegetationGen/VegetationMesh.h`)
builds the levels behind LOD 0 from the species, not by simplifying the mesh. `AutoLod::store` (split
out of `AutoLod::generate`) writes them into the mesh's own file, chunks MLDI/MLOD, so everything that
reads an Auto-LOD chain reads this one.

```cpp
StaticMeshAsset mesh = buildVegetationMesh(species);   // then path, id, material
std::vector<StaticMeshAsset> levels;
const AutoLod::Chain chain = buildVegetationLods(species, mesh, levels);
AutoLod::store(mesh, chain, std::move(levels), contentRoot);
```

| Preset | Triangles per level | Starts at (1080p, 60 degrees, 2 px) |
|---|---|---|
| Broadleaf Tree | 1105, 398, 210, 7 | 27, 44, 66 m |
| Bush | 631, 208, 7 | 14, 21 m |
| Grass | 12, 8, 4 | 13, 20 m |
| Fern | 18, 10, 6 | 11, 16 m |

- **Middle levels:** half the cards each time. Those that stay keep place, random value and phase and
  grow by the square root of the share. Twigs are not drawn; main branches lose rings and sides.
- **Last level:** at most 8 triangles. Tree and bush: two crossed cards as big as the crown and a trunk
  of three triangles. Grass: one cross. Fern: three fronds.
- A level that keeps more than 90 % of the one above is left out (Auto-LOD's rule), so a small plant can
  have fewer levels than `lodCount`. The presets keep all of theirs.

## Handoff

- **Topic / step:** 363 vegetation generator, step 5 (LOD chain)
- **Branch:** `claude/vegetation-generator-season-material-defaults` (pushed: yes). The code is commit 84b317372, which by mistake carries step 4's message ("leaf cards, crossed grass ...").
- **Done:** every species gives a chain with strictly falling triangle counts, last level <= 8, stored and read like an Auto-LOD chain.
- **Files touched:** `src/HE_Tools/src/VegetationGen/VegetationMesh.{h,cpp}`, `src/HE_Tools/src/MeshSimplify/AutoLod.{h,cpp}` (`store`), `tests/test_vegetation_mesh.cpp`
- **Verified:** Windows, MSVC Release: full ctest 422/422; the vegetation and Auto-LOD cases are 31 cases / 9479 assertions. All levels looked at in a Blender render, enlarged and at the pixel size where they take over.
- **Not verified:** Debug, GCC/Clang, the engine's own renderer, frame time in a foliage layer.
- **Decisions taken:**
  - The last level uses the species' material, not `Impostor::bake`: a level inside the mesh file draws with the mesh's slots, a baked picture would not follow the seasons, and there is no leaf texture to bake yet. `AutoLodApply::applyImpostorLevel(..., previousCard = last level's id)` can still replace it.
  - `worldError` of the last level is chosen, not measured: plant about 80 px large, at least 1.5x the level above. The others are geometric.
  - The briefing said LODs are separate mesh assets; the code keeps them inside the mesh file. The code won.
- **Traps:**
  - **Material:** on a crown card the whole part n of `floor(Alpha) / 16` is 1..3 (0 everywhere else): repeat the leaf mask `n + 1` times each way and round the crown off in the unrepeated UV. Without it the far tree is a dozen huge blobs. The phase is now the *fraction* of that value.
  - **Density:** two crown cards thin in steps (1/4 one card, 3/4 both), so a tree at 0.5 is one flat card from afar. Thin inside the crown card too (the holes of `seasonLeavesMaterial()`).
  - `Importer::writeAsset` keeps a file's old levels when the mesh comes without any; `AutoLod::store` clears them.
- **Pending:** the far crown is thinner than LOD 2 with the stand-in mask: tune the mask's coverage in the material. 20000 cards take 2 s (`cardError`, all pairs).
- **Next steps:** 1. Material with the two points above. 2. Command line and editor: the four lines at the top, then `AutoLodApply::fillFoliageLayer`.
