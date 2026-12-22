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

- **Bindless material variant on Vulkan** (same switch; needs descriptor indexing with a variable-count,
  update-after-bind texture array). `bindlessSource(glsl, /*vulkan=*/true)` puts the whole variant in set 1
  (samplers 0/1, table 2, `texture2D[]` last at 3), so the material set 0 is untouched. The material pipeline layout
  gains set 1 and an 8-byte fragment push constant, for classic and bindless pipelines alike (no set disturbance
  between them). Device creation enables the descriptor-indexing features (in `v12` when DLSS's struct is in the
  chain). `updateBindlessSet` (after `uploadGpuScene`): one set per frame in flight, rewritten in place only where a
  slot, the sampler or the table buffer changed; a grown array gets a new pool, the old one retires; a texture
  invalidation clears the remembered views. Both samplers are `worldSampler()`, as the classic heTex0/heTexP bind on
  this backend. heTex0: an override material without its own texture samples white (meshMaterial = material),
  exactly as the classic bind does. The draw-id rule moved into `GpuSceneMirror::bindlessDrawIds` (Metal uses it too).
  Wired into the G-buffer pass, plain and instanced; the bindless twin builds in the frame like Vulkan's classic one.

- **Step 6e: Masked casters cast through their mask** (Metal, Vulkan, GL 4.1; `HE_SHADOW_MASKED=0` draws them solid
  again). `MaterialShaderLibrary::shadowMaskSource` cuts a G-buffer fragment right after its first `) discard;`
  (colour outputs dropped, origin prologue only when the mask reads it; empty without a mask test).
  `flagMaskedCasters` (MaterialScalars) marks a caster whose material or any section's is `blendMode == 1`;
  `batchDepthRuns` with `maskedApart` hands those over in `DepthBatchList::masked` instead of their runs. Each backend
  draws them after the runs of a layer, instanced, per slot: a Masked material through a depth-only twin of its
  instanced material pipeline (WPO vertex included, `U.mvp` = the layer's matrix, same textures and params as the
  G-buffer draw), an opaque slot through the plain instanced depth pipeline. Metal: `GetOrBuildMaterialPipeline(...,
  shadow)` (depth-only descriptor, own key). Vulkan: same flag (`m_shadowPass`, LESS, dynamic depth bias, no colour);
  its material descriptor sets come from this frame's pool and ring, which the shadow pass now starts when it runs
  first (DrawScene then leaves them); one ring slot per layer and (material, params), since U holds only the layer's
  matrix; a full ring or a pipeline still building casts the slot solid, never nothing (Metal likewise while pending).
  The hand-over is a flag per recording (`m_matStartedByShadow`), not the submit serial: an RVT page records and
  submits without bumping it, and DrawScene must still reset per page.
  GL: the instanced G-buffer program form of the cut source, own key.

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

- Bindless on Vulkan (MoltenVK, same witness): switch on vs off pixel-identical, 2084 draws on the variant.
  Negative check (all slots white): 16.5 % of pixels differ. Validation layer (loader recipe in
  `docs/moltenvk-macos-2026-11-06.md`, plus `install_name_tool` on the copy's engine dylib, which names MoltenVK by
  absolute path), frame 700 and a travel with three unloads and reloads: only MoltenVK's primitive-restart note and
  one "layout not supported" for the bindless set. That one is MoltenVK's `vkGetDescriptorSetLayoutSupport`, which
  refuses anything above 16 textures (maximum 30) regardless of its argument buffers, so on a portability device the
  query is skipped (other drivers halve the array until it is supported). Measured against the query: with 40 fake
  textures registered before the first frame (the witness's real ones then sit at slots 41 to 52) and 1500 more at
  frame 300 (the array grows from 1024 to 3106 mid-run, old pool/buffer retired), frame 650 is pixel-identical to
  the switch-off frame on Vulkan and on Metal, and a 2000-frame travel with both under validation (Vulkan layer,
  `MTL_DEBUG_LAYER=1`) shows nothing new. (Temporary `HE_DBG_BLSEED` hook, removed again.)
- Profile, travel 4200 frames on Vulkan: off median 15.48 ms, worst 33.5 ms; on 15.26 / 33.8 ms, all worst frames
  `WaitFrame`. `Vulkan::BindlessTextures` median 0.001 ms, 3.9 ms once (a cell's textures upload, as on Metal).
  VRAM at 30 s +64 MB with the switch on (textures upload when the cell arrives).
- ctest 423/423 (test_material_graph checks the Vulkan form's set 1 layout and that it compiles to SPIR-V).

- 6e, fir witness (top-down onto the canopy, `W.hescene` camera [126,25,60] pitch -55), frame 650, mask vs solid:
  Metal 37.4 %, Vulkan 32.0 %, GL 4.1 38.9 % of pixels differ (>8). Negative check, mask test forced off (temporary
  `HE_DBG_MASKCUT0` hook, removed): 0.0 % against solid on all three, so the difference is the cutout only. 24 masked
  objects in the first view. Metal validation (`MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=1`): clean. Vulkan layer,
  700 frames and a 1800-frame travel: only MoltenVK's usual feature note (the cut source first declared the G-buffer
  outputs, a warning per output; they are stripped now). `test_material_graph` "Shadow mask variant",
  `test_rendergraph` "batchDepthCasters with maskedApart".
  Ring full forced (temporary `HE_DBG_MASKFULL`, removed): Vulkan frame identical to the solid one.
- 6e cost on a free GPU (fir witness, game, Metal, 2 alternating pairs, HE_PROFILE_DETAILED): Shadow pass 2.64 ms
  solid vs 10.6 ms masked, whole frame 20.1 vs 28.0 ms GPU. The cost is the discard itself: the same cut pipeline
  with the discard removed (temporary hook) measures 2.66 ms, as solid. Drawing the masked casters front-to-back or
  back-to-front in light space (temporary hook) changes nothing (10.57 to 10.59 ms). The mask fragment is one
  texture read and the test, nothing else. Kept as it is: a cheaper look (far cascades solid, a blurrier mip) would be
  a visible change. `HE_SHADOW_MASKED=0` remains the switch for a project that wants the 8 ms back.

## Open on Windows and the PC backends

- D3D12/D3D11/GL 4.5: upload the material table (the mirror is shared code), bindless textures (D3D12 descriptor
  heap, D3D11 none: stays classic), indexed texture access in the HLSL/GLSL 4.5 material shaders.
- Vulkan on a native driver: the bindless variant has only run on MoltenVK. Never executed: the layout-support
  halving loop (skipped on portability devices), the descriptor-indexing flags in DLSS's `v12` and their fold into
  XeSS's `VkPhysicalDeviceVulkan12Features` (both PC-only chains). Needs the pixel A/B and a validation run on the
  RTX 4070 and on Linux (lavapipe CI has no bindless witness yet).
- `VK_EXT_descriptor_heap` (spec: use it where the driver has it): MoltenVK does not offer it, so it is not wired;
  evaluate on the PC drivers.
- 6e on D3D11/D3D12/GL 4.5: the masked shadow draw (the cut source is backend-neutral GLSL; HLSL needs the same
  cut through the material HLSL path, and their shadow passes their own masked list). Pak: the shadow twin is not
  baked (`MaterialShaderBake`), a packaged game cross-compiles it at runtime (Vulkan builds it in the frame).
- 6e, all backends: a mask that reads the Vertex Color node (`U.color`) sees white in the shadow; the G-buffer passes
  base colour times instance tint. Goes away when the GPU path draws the shadow from the tables (step 7 reads tint
  from `GpuInstanceExtra`); until then such a mask casts as if untinted.
- GL 4.1 (macOS) stays classic for this step: no SSBOs, no bindless, and it is the CPU tier that never takes the GPU
  path. GL 4.3+ with `GL_ARB_bindless_texture` (NVIDIA/AMD) or texture arrays is PC work.

## Handoff

Next steps in order:
1. 6e cost: measured (see above, +8 ms Shadow on the fir witness, the discard itself). A project-level switch next
   to the env var would let a game choose; not built (nobody asked).
2. Vulkan material pipelines off the frame (the classic and the bindless twin both build in the frame there; no
   witness frame shows it yet, a scene with many new materials would).
3. Bake the bindless twin into the pak with the others (`MaterialShaderBake`) once the switch becomes the default.
