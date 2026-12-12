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
  instances and sections whose material id is 0.
- **Material class** `gpuMaterialClass(blendMode, opacity, wpo, displacement, domain)`: Opaque/Masked go to the
  GPU path; Translucent (blend mode 2 or scalar opacity below 1) stays sorted forward; WPO, displacement and the
  UI domain stay classic (Classic). Pure function, tested.
- Metal and Vulkan upload the table with the other tables (`Metal::GpuScene`, `VulkanRenderer` GPU scene upload).

## Verified

- `test_gpu_scene`: class function, table fill (section-only material, params padded with 0, texture id ↔ uuid,
  non-resident material = 0), no upload on an unchanged frame, one entry on a param edit, late material arrival.
- Game witness (`scratchpad/gamewit`, camera at the fir cell) with `HE_EXTRACT_VERIFY=1`: no table mismatch on
  Metal or Vulkan over 1500 frames of camera travel; frame 650 pixel-identical to the step-5 build on both
  (nothing draws from the table yet). `Metal::GpuScene` median 0.000 ms, worst 0.034 ms. ctest 423/423.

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
3. Material pipelines and draw-material textures off the frame (Metal `MaterialPipelineBuild::CrossCompile` 11 ms,
   `WarmupMaterials` 32 ms, 8 x `ContentManager::load` 0.9 ms in the fir witness's worst frames).
4. Masked fragment path in the Metal shadow pass.
