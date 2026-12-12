# GPU-driven step 6: materials as data (2026-12-12)

Topic 384, step 6. Mac only (Metal, Vulkan/MoltenVK); GL 4.1 stays on the classic per-draw path.

## Done

- **Material table** in `GpuSceneMirror` (`GpuScene.h`, `GpuMaterialEntry`, 320 bytes): base colour and opacity,
  metallic, roughness, class and flags, the material's own HeParams block (64 floats), 8 texture slots
  (0 = `heTex0` base colour, 1..4 = the graph's `heTexP0..3`). A texture slot holds a dense texture id
  (`textureIdOf`), the index the bindless table will use; `textureUuids()` says which asset belongs in that slot.
  `resolveMaterials(lookup)` runs every frame after `resolveMeshes`: every material id the tables name is asked
  of the lookup, a changed entry (param edit, texture arrived, material arrived) goes up as a dirty range.
  Not resident = entry 0, the draw stays classic. `materialsMatch` in `HE_EXTRACT_VERIFY`.
  `contentMaterialLookup(cm)` is the one lookup both backends use; it never loads (resident ids only).
- **Mesh table** entries carry the mesh's own material (`GpuMeshEntry::materialId`, 32 bytes now), for
  instances and sections whose material id is 0. A mesh whose material is not resident yet is asked again each
  frame (`m_meshMaterialPending`, the lookup's `materialComing`) until it is.
- **Step-5 gate widened**: a streamed mesh now waits for every material it draws with (its own and each section's)
  and every texture they sample (base texture and the graph's project textures). Before, the fir's section
  materials (FirTwig, FirTrunkA) and their normal/ARM textures were loaded synchronously in the frame.
- **Material class** `gpuMaterialClass(blendMode, opacity, wpo, displacement, domain)`: Opaque/Masked go to the
  GPU path; Translucent (blend mode 2 or scalar opacity below 1) stays sorted forward; WPO, displacement and the
  UI domain stay classic (Classic). Pure function, tested.
- Metal and Vulkan upload the table with the other tables (`Metal::GpuScene`, `VulkanRenderer` GPU scene upload).

## Verified

- `test_gpu_scene`: class function, table fill (section-only material, params padded with 0, texture id ↔ uuid,
  non-resident material = 0), no upload on an unchanged frame, one entry on a param edit, late material arrival.
- `test_gpu_scene` also: a mesh's material arriving after the mesh. `test_contentmanager`: a section's own material
  and its graph texture are resident when the mesh registers.
- Game witness (`scratchpad/gamewit`; note the game loads `gamewit/HorizonEngine/libHorizonEngine.dylib`, a copy
  next to the executable is ignored): the table holds the 4 fir materials, each with base, normal and ARM texture
  ids, the twig one masked. Frame 650 pixel-identical to the step-5 build on Metal and Vulkan (nothing draws from
  the table yet). Travel 4200 frames: Metal median 8.7 ms, worst 25.7 ms (all `NextDrawable`, vsync wait; before
  the wider gate 37.3 ms with material loads and pipeline builds in the frame), no `ContentManager::load` over
  0.3 ms in any frame; Vulkan median 14.9 ms (GPU-bound). `Metal::GpuScene` median 0.001 ms, worst 0.088 ms.
  `materialsMatch` passing is no evidence (it runs the same lookup right after the resolve); it catches a missed
  resolve only.

## Open on Windows and the PC backends

- D3D12/D3D11/GL 4.5: upload the material table (the mirror is shared code), bindless textures (D3D12 descriptor
  heap, D3D11 none: stays classic), indexed texture access in the HLSL/GLSL 4.5 material shaders.

## Handoff

Next steps in order:
1. Bindless texture table: Vulkan one update-after-bind set of `texture2D[]` sized from `GpuDrivenCaps::bindlessTextures`
   plus shared samplers (device creation must enable the descriptor-indexing features); Metal an argument buffer
   of textures with `useResource`. Filled from `textureUuids()` as textures become resident.
2. Graph compiler: indexed texture access (`heTex0`/`heTexP{k}` read through the material entry) behind a switch;
   pixel A/B switch on and off in the witness.
3. Material pipeline builds off the frame: with the wider gate they no longer show in the travel's worst frames,
   check again with a cell whose material is new to the run (cross-compile 11 ms each on Metal).
4. Masked fragment path in the Metal shadow pass.
