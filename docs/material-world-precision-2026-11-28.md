# Material graph: world-position precision far from the origin (Thema 357, 2026-11-28)

The owner's report: on a 100 km landscape, looking flat along the ground from just above it, the ground at the lower
edge of the picture flickers when the camera moves, worst on a puddle. Camera 8.7 km from the world origin.

## Cause

A material's World Position was `vWorldPos + heLight.worldOrigin`, one float32 sum. Its step is 1 mm at 8.7 km and
4 mm at 45 km, and a pixel at the lower screen edge covers about 1 mm of ground. Tiled uvs, the bombing hex grid, the
noise lattices and the normal frame's screen derivatives were all taken from that rounded number: grain per pixel,
and a different grain every frame the camera moves. The floating origin does not help: the sum is formed in the shader.

Measured (the owner's project, camera 0.4 m up, pitch -2.3 deg; mean |horizontal neighbour difference| of the lower
third of the picture): see the table under Verified. Pictures: `material-world-precision-2026-11-28/` (`before-after-4-backends.jpg`).

## What changed

1. **Two more varyings on every graph-material vertex stage** (`MaterialShaderLibrary.cpp`: `assembleVertex`, the
   tessellation control / eval stages and the D3D hull / domain shells, the UI vertex, the tile landscape's material
   vertex): `vWorldLo = mat3(model) * pos` (location 4) and `flat vWorldHi = model[3].xyz` (location 5).
   `vWorldPos` is unchanged and still what lighting reads.
2. **The graph carries a position in two parts** (`MaterialGraph.cpp`, `EmitCtx::outOrg`): World Position is
   `heRel` (relative to `heOrgS`, the camera position snapped to 256 m) plus `heOrg`. Split, Combine, Add,
   Subtract, Multiply / Divide by a plain value, Panner, Reroute, Static Switch and function pins hand both parts on.
   - Texture reads: `uv = lo + fract(org)`.
   - Bombing (`heBombGrid`, `heBombGridV`, `heBombCells`): `heBombOrg` gives the origin's hex to the hash and the
     fraction of what it took off back to the taps, so the pattern is where it was.
   - Integer-hash noise (`heFbmI`, `heFbmIGrad`): the origin's whole cells go to the lattice index (`ib`).
   - Every other node reads the sum, as before (a snow line compares a height: that is what it wants).
3. **The normal frame** (`hePerturbNormal`, the guarded bombing form) takes its position derivatives from `vWorldLo`.
4. The five shipped `M_AutoLandscape*.hasset` are regenerated (their baked GLSL is what an exported game runs).

## Handoff

- **Topic / step:** Thema 357, one step (done in one go, by the owner's order).
- **Branch / commit:** release/0.8.0, see the topic's result post for the sha (pushed: yes).
- **Done:** ground texturing, bombing, puddles / noise and normal maps of graph materials keep their precision at any
  distance from the world origin, in the editor and in a game, with or without the floating origin.
- **Files touched:** `src/HE_Core/src/MaterialGraph/MaterialGraph.cpp` (EmitCtx::outOrg, inputParts, preciseUv,
  bombGrid, latticeCoord, the main() prologue, the helpers' new arguments), `src/HE_Rendering/src/material/
  MaterialShaderLibrary.cpp` (the varyings), `tests/test_material_graph.cpp` (the new case),
  `tests/test_auto_landscape_variants.cpp` (golden hash retaken, on purpose).
- **Verified (NN-WS03, RTX 4070, a private build tree):**
  - he_tests, the material / landscape / RVT / weather / shader files: 534 cases green. They cross-compile every node
    to HLSL, SPIR-V and GLSL 4.30, link GL programs and build D3D12 PSOs on WARP, tessellated ones included.
  - Pictures on OpenGL, Vulkan, D3D11, D3D12 at 0 / 8.7 / 45 km: the numbers are in the result post of the topic and
    in `material-world-precision-2026-11-28/numbers.txt`; the 45 km grain is gone on all four, 0 km is unchanged.
  - The 256 m snap of `heOrgS`: two frames 0.1 m apart across the boundary differ as much as two frames 0.1 m apart
    beside it (D3D12, 45 km): no pop.
  - The bombing pattern and the puddle outlines at 0 and 8.7 km are where they were before (same pictures).
- **Not verified:** Metal (no Mac here: the MSL comes from the same GLSL through SPIRV-Cross, but nothing ran).
  A camera in motion (stills only). The tile landscape and UI materials with World Position (compiled and linked by
  the tests, not drawn). Tessellated materials on real hardware. A packaged game with the floating origin on.
- **Decisions taken:**
  - The two varyings are in EVERY graph fragment's header, used or not: D3D links by register, and a pixel shader
    that reads SV_Position must list every varying the vertex stage writes before it (the PSO test caught this).
  - `heOrgS` is derived in the shader from `heLight.camPos`: no new uniform, no backend change.
  - `vWorldHi` is flat: a constant interpolated with perspective comes back an ulp off, which is the millimetre again.
- **Traps:**
  - `landscape_tex_gen` runs the `HorizonCore.dll` BESIDE it, which a rebuild of the DLL alone does not refresh:
    copy it over before regenerating, or the tripwire tests keep failing.
  - Metal compiles with fast math: if it reassociates `vWorldLo + (vWorldHi - heOrgS)` the precision is gone. Check
    the 45 km picture on a Mac first.
- **Known limits (not bugs found, limits accepted):**
  - `org * frequency` and `org / tile` are single float operations: the whole pattern sits up to 2^-24 of that
    product off (0.06 noise cells for a 20-cells-a-metre noise 45 km out), the same for every pixel, and shifts by
    that much when `heOrgS` snaps. Not visible in the snap test.
  - Sine, Fract, Checker, the float-hash noises and World Noise read the sum and are as coarse as before.
  - The RVT read (`heRvtSample`) and the lighting still take `vWorldPos`: their texels and terms are coarse enough.
- **Next steps:** 1. Run the 45 km picture on Metal. 2. If a project needs it, give Checker / Sine the two parts.
