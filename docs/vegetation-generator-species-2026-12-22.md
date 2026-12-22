# Vegetation generator: species description

`HE::VegetationSpecies` (`src/HE_Tools/src/VegetationGen/VegetationSpecies.h`) is the input of the
generator: kind (tree, bush, grass, fern), trunk, up to 3 branch levels, leaf cards, seed, LOD count.
The fields and their units are documented in the header.

File form: JSON with `"version": 1`, `kind` as a lower-case string, `branches` as an array.
Unknown keys are ignored, missing keys keep the struct default. A newer version, a wrong type or a
value outside the ranges at the top of `VegetationSpecies.cpp` is rejected; save refuses the same
data, so a save never leaves a file that does not load.

## Handoff

- **Topic / step:** 363 vegetation generator, step 2 (species description)
- **Branch / commit:** `claude/vegetation-generator-season-material-defaults` @ `4f7e7bbac` (pushed: yes)
- **Done:** species struct, four presets (`vegetationPresets()`), JSON file save/load. No mesh, material or editor.
- **Files touched:** `src/HE_Tools/src/VegetationGen/VegetationSpecies.{h,cpp}`, `src/HE_Tools/CMakeLists.txt` (part of `HorizonImporters`), `tests/test_vegetation_species.cpp`, `tests/CMakeLists.txt`
- **Verified:** macOS, Release: `test_vegetation_species.cpp` 5 cases / 57 assertions; full `ctest -j6` 419/419.
- **Not verified:** Windows/Linux builds and Debug locally (CI was started after the push). The preset values have never been turned into a mesh. No formatter config in the repo, so none was run.
- **Decisions taken:** `lodCount` counts LOD 0 too (1..8 = 1 + `FoliageLayer::kMaxLods`). `trunkHeight` 0 means no woody stem. `leafCards` doubles as blade/frond count for grass and fern.
- **Traps:** a new field goes into the struct and into `speciesFields`/`branchFields`, and gets a non-default value in the test; otherwise it is silently not saved.
- **Next steps:** 1. Mesh generation from a species (integer RNG only, for determinism across compilers; see `docs/research/physik-vegetation-navigation.md` §2). 2. Tune the preset values once they can be seen.
