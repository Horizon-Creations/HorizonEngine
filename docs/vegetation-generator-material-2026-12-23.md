# Vegetation generator: one material per species

`HE::buildVegetationMaterial(species, lod0)` (`src/HE_Tools/src/VegetationGen/VegetationMaterial.h`)
returns the node-graph material for every level of a species: lit, Masked (cutoff 0.5), double-sided,
no texture, no new node type.

```cpp
const StaticMeshAsset mesh = buildVegetationMesh(species);
MaterialAsset material = buildVegetationMaterial(species, mesh);   // then path, id
```

| Preset | Nodes (budget 96, in the test) | Leaf shape |
|---|---|---|
| Broadleaf Tree, Bush | 88 | four pairs of leaves on a twig |
| Fern | 66 | frond, twelve pairs of leaflets |
| Grass | 63 | seven bent blades |

| Parameter | Default | Does |
|---|---|---|
| LeafColor | per kind | leaf albedo; each card 0.75 .. 1.25 of it by its Seed |
| BarkColor | brown | wood; only when the mesh has wood |
| Translucency | 0.35 | `max(-N.L, 0) * sun colour * leaf colour` on Emissive, cards only |
| Wind | 1 | Wind Sway for the plant, plus a flutter of each card about its root |

- **Leaf shape.** The graph computes `outside`, how far a point is outside the leaf (below 1 is leaf). The
  mask is `1.5 - outside` (blades 1.35), so it runs smoothly through the cutoff. Wood: mask 1.
- **Crown cards.** The leaves repeat n + 1 times, `r^4` of the unrepeated UV takes the corners off.
- **Bend Height** is the top of LOD 0, a constant in the graph: a changed species needs its material rebuilt.

## Handoff

- **Topic / step:** 363 vegetation generator, step 6 (material defaults)
- **Branch:** `claude/vegetation-generator-season-material-defaults` (pushed: yes)
- **Done:** every species has a material that shows a plant without editing, on every LOD.
- **Files touched:** `VegetationGen/VegetationMaterial.{h,cpp}`, `MatGen/MaterialBuilder.h` (mat_gen's graph builder, moved out of its `main.cpp` unchanged), `src/HE_Tools/CMakeLists.txt`, `tests/test_vegetation_material.cpp`
- **Verified:** Windows, MSVC Release: full ctest 423/423 (`sdk_example_project` in a second run: it needs the vcvars environment, the first one had none). All four materials cross-compile for Metal, GL 4.1, GL 4.3, ES 3.0, HLSL and SPIR-V (forward, clustered, G-buffer, vertex, instanced vertex); FXC accepts the HLSL. mat_gen writes the same 16 files byte for byte as before the move. Rendered headless as a foliage layer: the tree on D3D11, D3D12, Vulkan and OpenGL (mean difference to D3D12 over the tree 0.05, 0.26 and 2.7 of 255), deferred on D3D12 (0.07 to forward), calm against storm (the crown moves, the trunk's foot does not), the tree's four levels, grass, bush and fern on D3D12, grass on OpenGL.
- **Not verified:** Metal on a device, Debug, GCC/Clang, frame time (not measured).
- **Decisions taken:**
  - Procedural leaf shape, no texture: the material needs no second file and the shape follows the kind.
  - Default colours sit in the material per kind, not in the species file: they are parameters.
  - Not an entry of mat_gen: its order is the UUIDs of the shipped materials, and this one depends on the species.
- **Traps:**
  - The asset holds only the graph. To write it: save, load, save again (as mat_gen does), or an exported game has no shader.
  - `MatCpuProgram` runs the graph only with Particle and Sun replaced; see `CardShader` in the test.
  - A picture of the plant needs its mesh: on a sphere (`HE_DUMP_MATTESTASSET`) Seed is 0 and everything is bark. `HE_DUMP_FOLIAGETEST` with `HE_DUMP_FOLIAGEIMPOSTOR=0:<mesh>:<material>` draws any mesh of the project.
- **Pending (outside this step):**
  - The shadow pass has no alpha test and no World Position Offset: cards cast the shadow of the whole quad, and it does not sway. True of every Masked material.
  - The GI colour of these materials is white: `matGraphApproxSurface` folds neither If nor Particle.
  - `MaterialAsset::doubleSided` is not in the file format. No backend culls today, so nothing shows.
  - OpenGL draws the foliage field without the shadows the other backends show; not looked into.
- **Next steps:** 1. Season inputs: tint goes between `leaf` and `base`, snow after it. Density: keep a card when `Seed <= density`, and raise `outside` as density falls so the two crown cards thin inside too. The budget has 8 nodes left for tree and bush; raise it knowingly. 2. Command line and editor: write mesh, levels and material as above.
