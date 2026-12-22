# GI reflections: the hit shows its materials and textures (2026-12-22)

A scene of textured meshes reflected plain white. A ray hit had ONE flat colour per object: the CPU fold of
the graph's BaseColor. A Texture Sample does not fold, so the fold stayed at its white default, and an object
with several material slots had no single material to ask at all. In a textured scene that is everything.

## How it works now

| Part | Where | What |
|---|---|---|
| Fold | `MatGiTexture.h`, `matGraphApproxSurface` | BaseColor, Emissive and the mask as `texture(uv * scale + offset)[channel] * mul * parameter + add`. Exact for chains of that shape; where a second texture or a per-pixel input joins in, the main texture wins |
| Pak | chunk `MGIT` | the fold, because a packed material may ship without its graph. Optional chunk, no version bump; pack pipeline version 6 |
| Triangle | `packGiTriangleAttributes` (`GiBvh.h`) | mesh UV (14 bit fixed point over the mesh's UV range) and material slot (0..63) in the unused `.w` lanes of `GiBvhTriangle`: no new buffer, the traversal does not notice |
| Table | `GiSurfaceTable` | per frame one `GiMaterialGpu` (144 B) per slot, objects that look alike share a run; ONE texture array with a 256² sRGB tile per texture, made on the CPU from any format within 4 ms a frame |
| Kernels | HLSL (+ generated DXR twin), GLSL x3, MSL x2 | slot and UV of the hit, a mip from the reflected pixel's footprint, Masked materials let the ray through (12 layers at most) |

Three more things were wrong in the same picture and are fixed with it:

- **Roughness of the mirror.** The pre-pass of GL, D3D and Vulkan took the asset's plain `roughness` (0.5) for every
  graph material, so each graph mirror traced a wide lobe. `resolveMetallicRoughness` answers from the graph:
  folded constants, a Float parameter's live value, the object's own override; with a roughness TEXTURE the asset's
  plain field stays the answer (0.5 for those made every plank and wall trace: 32 ms instead of 14 on the software kernel).
- **The tile landscape** (`LandscapeWorldComponent`) is no mesh and was in no D3D or Vulkan reflection: a mirror showed sky where
  the meadow is. The kernels now march the height clipmap the shadow kernels already have; the colour is the auto
  landscape's rule or the ground material's mean.

- **Meshes still streaming.** A mesh the GI build asked for before it was loaded was cached as "no geometry" for good and traced
  as a one-metre cube: in the exported game other houses were missing from the mirror (and from the ray-traced
  shadows) on every start. It is asked again now.

The probes' diffuse bounce is untouched on every backend: it would change the light of every existing scene.

## Limits

- 256 textures, 256² each (88 MB at most, 22 MB for the village's 40). Past that a material reflects without its picture.
- Lerp of two textures shows one; Power and other curves show the texture without the curve; material functions do not fold.
- Shadow rays at a hit see Masked cards as solid, like the primary ray-traced shadows.
- Not in reflections, as before: foliage clusters (grass), skinned meshes, objects with `castsShadow` off.
- The tile landscape is one mean colour without an auto landscape material: its hit has no mesh UV.
- The software kernels' rays are shorter (`giReflMaxDistance`), so far treetops fade into the sky there, as before.
- D3D11 keeps its reflections switched off (the 22 ms of Thema 191 step 4). `HE_D3D11_GI_REFL=1` turns them on for a witness.

## Measured

The village (`F:/MedievalVillage`), exported game, RTX 4070, D3D12, 1080p, a 9 x 5 m mirror in view, Low quality, two runs each:

| `GIRefl` | before | now |
|---|---|---|
| ray tracing hardware | 0.25 / 0.26 ms | 0.31 / 0.31 ms |
| software kernel (`HE_GI_REFL_HW=0`) | 32.4 ms (one run) | 36.6 / 37.1 ms |

The whole GPU frame stays at 29.5 ms with the hardware. The software path was too slow for this scene before and still is: it
walks all ~5000 instances per ray, there is no tree over them. Its traversal asks for holes itself; a loop around it
that starts again behind each hole doubled the pass even where nothing had holes.

A game packed by an editor without this change has no `MGIT` chunk and keeps its flat colours; one packed by an older state of
this branch traces its textured roughness at 0.5 (88 ms on the software kernel). Export again before measuring.

## Handoff

- **Topic / step:** GI reflections show materials and textures.
- **Branch / commit:** `claude/gi-reflection-textures`.
- **Done:** mirrors, glass and wet stone show the scene with its textures instead of white shapes, and the ground.
- **Files touched:** `src/HE_Rendering/src/GiSurfaceTable.cpp`, `src/HE_Rendering/src/GiBvh.cpp` (packing),
  `src/HE_Core/src/MaterialGraph/MaterialGraph.cpp` (`texFoldNode`), `src/HE_Core/src/ContentManager/TextureBlockDecode.cpp`
  (`buildTextureTile`), the reflection kernels and each backend's `updateGiAccel` / `runGiReflections`.
- **Verified:** pictures of a mirror on the village plaza: D3D12 (DXR and software kernel), Vulkan (ray query and software kernel, no
  new validation message), D3D11 (witness switch), OpenGL (live viewport), and the exported game on D3D12; `test_gi_surface_table.cpp`; every embedded shader through
  FXC / glslang in the build.
- **Not verified:** Metal at run time (written without a Mac: compiled by CI only), a scene with more than 256 textures.
- **Traps:**
  `gi_refl_hw.hlsl` is generated: change `kGiReflCSHLSL`, then run `scripts/gen_gi_refl_hw_hlsl.py`. The GLSL and MSL
  copies are by hand; `test_gi_surface_table.cpp` compares them.
  `GiSurfaceTable::begin` may load a texture: hold no asset pointer across it.
  `scene_screenshot` over MCP returns black on OpenGL (it did before); use `HE_DUMP_LIVE`.
- **Next steps:** 1. Diffuse GI: the probes of D3D and Vulkan still bounce white for every graph material; `GiSurfaceTable` has the mean.
  2. Ray-traced sun shadows: let Masked materials through, the table is there. 3. Grass in reflections.
  4. A tree over the instances for the software kernels (37 ms in the village without ray tracing hardware).
