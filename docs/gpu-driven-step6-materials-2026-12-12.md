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

- **Bindless material variant on Metal** (`HE_BINDLESS_MATERIALS=1`, default off; needs tier-2 argument buffers):
  `MaterialShaderLibrary::bindlessSource` rewrites a material's forward or G-buffer GLSL. It drops the
  `heTex0`/`heTexP0..3` sampler declarations and defines them as reads from `heBindlessTextures[]` (set 1, the
  argument buffer at fragment buffer 8) indexed through the material table (binding 66 → buffer 9). The draw's
  `{material, meshMaterial}` comes in a push constant (buffer 10). heTex0 falls back to the mesh material's base
  texture like the classic bind. Two shared samplers sit on slots 0/1, which the variant frees: clamp for heTex0,
  repeat for heTexP, as Metal binds them today. Materials with texture arrays, landscape weights, RVT or the UI
  backdrop get no variant (classic). `ShaderCompiler` `MslOptions::bindlessArgBuffer/pushConstantBuffer`.
  MetalRenderer: `UpdateBindlessTextures` (one `MTLResourceID` per dense texture id, resident textures only, white in
  slot 0 and for anything missing; the buffer grows by doubling and the old one lives 4 more frames),
  `BindBindlessForEncoder` (`useResources` + buffers + samplers, once per G-buffer encoder), `BindlessDrawIds`
  (only Opaque/Masked resident materials). Wired into the deferred G-buffer pass, plain and instanced draws.
  Forward opaque, blended and shadow draws stay classic (step 7 draws from the tables anyway).
- **Material pipelines cross-compile off the frame** (Metal): an async build now runs GLSL → SPIR-V → MSL on a serial
  queue with its own `MaterialShaderLibrary` (`CrossCompileMaterial`, `StartMaterialPipelineBuild(..., cross)`),
  then the Metal build as before. A new cell's materials cost a frame 23 ms (`WarmupMaterials`) before, 0 now,
  whether the switch is on or off. Blocking callers (material preview) still compile in place.
- **Base texture shares the graph cache's upload** (`ResolveMaterialTexture` → `ResolveGraphTexture` by asset id, plus
  its own retain): one GPU copy per texture asset. Witness: 446 → 443 MB.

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

- Bindless on Metal (fir witness, 700 frames, frame 650): switch on vs off pixel-identical, and off identical to the
  step-5 shot. 2080 draws took the variant. Negative check: every slot forced to white turned the firs white (18.3 %
  of pixels), so the textures really come through the table. Metal API validation (`MTL_DEBUG_LAYER=1`): no
  message. Travel with two unloads and reloads, switch on: no error, 5.3k to 6.6k bindless draws.
  `test_material_graph` "Bindless variant": forward and G-buffer GLSL rewritten and cross-compiled to MSL (buffers
  8/9/10 present) and SPIR-V; a texture-array slot gets no variant. ctest 423/423.
- Profile, travel 4200 frames: switch off median 8.72 ms, worst 25.7 ms; on 8.60 / 26.1 ms. All worst frames are the
  vsync wait, and no `WarmupMaterials` or `CrossCompile` shows in any frame. `Metal::BindlessTextures` median
  0.006 ms, 4.3 ms once when a cell's textures upload. That is the classic path's draw-time upload, moved earlier.
- VRAM with the switch on: +36 MB at 10 s, +52 MB peak. Bindless uploads a resident material's textures when it
  arrives, the classic path on first draw (here, loaded but not yet visible cells). Intended for a GPU-driven
  path. Textures of unloaded cells are not brought back (resident-only slots).
- Not verified: the editor's material preview and thumbnails after the shared base-texture cache (same upload, new
  key); a packaged game with the switch on (it cross-compiles the variant at runtime, no baked twin yet).

## Open on Windows and the PC backends

- D3D12/D3D11/GL 4.5: upload the material table (the mirror is shared code), bindless textures (D3D12 descriptor
  heap, D3D11 none: stays classic), indexed texture access in the HLSL/GLSL 4.5 material shaders.

## Handoff

Next steps in order:
1. Vulkan: the same variant (`bindlessSource` is shared GLSL). One update-after-bind set of `texture2D[]` sized from
   `GpuDrivenCaps::bindlessTextures` (set 1), the two samplers and the table in a set the material pipeline layout
   adds, push constant `{material, meshMaterial}`, the descriptor-indexing features enabled at device creation.
   Pixel A/B on MoltenVK.
2. Masked fragment path in the Metal shadow pass.
3. Bake the bindless twin into the pak with the others (`MaterialShaderBake`) once the switch becomes the default.
