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

- **Topic / step:** Thema 357, one step, plus the Metal cross-check. **Branch:** release/0.8.0 (pushed).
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
- **Verified on Metal (Apple M5, macOS 27.2.1, 2026-11-28; numbers and commands in `numbers.txt`):**
  - Pictures at 0 / 8.7 / 45 km, before (c5e7fe800, own build tree) and after: 45 km 11.35 -> 3.71, 8.7 km 6.17 -> 3.77,
    0 km 3.28 / 3.23 (`metal-before-after.jpg`). Fast math (`newLibraryWithSource`, `options:nil`) leaves the bracket
    alone; the MSL reads `in.vWorldLo + (in.vWorldHi - heOrgS)`. No shader option changed. Snap across x = 44928: no pop.
  - Wet ground (`HE_DUMP_WETNESS=1`, new; `HE_DUMP_RAIN` never wetted a dump): 45 km 3.40, 0 km 3.31. Dumps with a
    landscape now draw from pages when RVT is on: older dump numbers taken with the white ground do not compare.
  - RVT on: 0 / 8.7 / 45 km 3.40 / 3.92 / 3.80; against RVT off with the same settle settings the picture differs by
    0.01 / 255; no pop across the snap; pages alone (`HE_RVT_NATIVE_NEAR=0`) 0.99 / 1.03 at 0 / 45 km
    (`metal-rvt-45km.jpg`). This needed the two RVT repairs below.
  - The five shipped M_AutoLandscape variants draw at 45 km without RHI errors (`metal-variants-45km.jpg`); he_tests,
    the material / landscape / RVT / weather / shader files: 601 cases green after the repairs.
- **Repairs made on the Mac (this commit):**
  1. Codegen (`MaterialGraph.cpp`, `placeDecl`, `guardedWhole`): since f826141ea an integer-hash noise is several
     statements, so under an If it stayed in the body, ahead of the block that declares its frequency (the regenerated
     Water: `'n499' : undeclared identifier`, every backend). It moves into the branch whole again (case in
     `test_material_branching.cpp`). The landscape golden hash did not move.
  2. `Water.hasset` and `DisplacementDemo.hasset` regenerated with `mat_gen` (both bakes were pre-357). Water differs
     in the shader and in node ids only (operand order of the compiler); on Metal it draws as before (0.14 / 255).
  3. RVT, near ground white (not a 357 bug; since the auto landscape has RVT nodes): a near chunk kept the landscape's
     own material, which is the live part behind an RVT Read and has no pages. New `IRenderer::SetRvtNearMaterial`:
     near chunks take the driver's whole-material copy (`seg.fallback`). **Metal only** (`ApplyRvtSwaps`).
  4. RVT in a frame dump: the settle frames never ticked the driver (empty table). The dump now fills and ticks
     `m_rvtLandscape` (`EditorApplication.cpp`, above the settle loop). Also new: `HE_DUMP_AUTOLANDX`.
  The CI run of f826141ea was cancelled after 4 s; the 534 Windows cases were a local run, the Mac had 5 red there.
- **Back on Windows (NN-WS03, after the Mac):** repair 3 on the other four backends: their swap loops ask
  `RvtNearChunks::drawn` (D3D11 `:7791`, D3D12 `:12486`, Vulkan `:10338`, OpenGL `:13070`) and override
  `SetRvtNearMaterial`. RVT on equals RVT off at 0 / 8.7 / 45 km on all four (difference 0.00); without the change the
  D3D12 ground is white (control, `windows-rvt-near-ground.jpg`). The regenerated Water draws on all four
  (`windows-water-4-backends.jpg`). he_tests, the same five groups of files: 628 cases green.
- **Not verified:** DisplacementDemo drawn on hardware (cross-compiled by the tests only). The baked MSL of an
  exported game. Other Apple GPUs / OS versions. A camera in motion (stills only). The tile landscape and UI materials
  with World Position (compiled, not drawn). Tessellated materials on hardware (Metal has no stage for Displacement).
- **Decisions taken:**
  - The two varyings are in EVERY graph fragment's header, used or not: D3D links by register, and a pixel shader
    that reads SV_Position must list every varying the vertex stage writes before it (the PSO test caught this).
  - `heOrgS` is derived in the shader from `heLight.camPos`: no new uniform, no backend change.
  - `vWorldHi` is flat: a constant interpolated with perspective comes back an ulp off, which is the millimetre again.
- **Traps:**
  - `landscape_tex_gen` runs the `HorizonCore.dll` BESIDE it, which a rebuild of the DLL alone does not refresh:
    copy it over before regenerating, or the tripwire tests keep failing.
  - A dump with RVT on and a white ground measures as "no noise": check the log line "frame dump with the Runtime
    Virtual Texture" and look at the picture. Look across the large coordinate, or the grain is horizontal stripes.
- **Known limits (not bugs found, limits accepted):**
  - `org * frequency` and `org / tile` are single float operations: the whole pattern sits up to 2^-24 of that
    product off (0.06 noise cells for a 20-cells-a-metre noise 45 km out), the same for every pixel, and shifts by
    that much when `heOrgS` snaps. Not visible in the snap test.
  - Sine, Fract, Checker, the float-hash noises and World Noise read the sum and are as coarse as before.
  - The RVT read (`heRvtSample`) and the lighting still take `vWorldPos`: their texels and terms are coarse enough.
- **Next steps:** 1. If a project needs it, give Checker / Sine the two parts. 2. `MetalRenderer::ApplyRvtSwaps` can
  take `RvtNearChunks::drawn` too (same behaviour, not changed from Windows: no Mac to build it).
