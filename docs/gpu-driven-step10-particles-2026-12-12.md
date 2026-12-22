# gpu-driven step 10: ParticleGraph sprites as one instanced draw per emitter on Vulkan

Topic 384, Hive step 2180. Before: GL and Metal drew `RenderWorld::particleBatches` (one instanced draw per emitter,
round sprite, colour/alpha over life on the GPU). Vulkan, D3D11 and D3D12 got one billboard `RenderObject` per
particle through the mesh path: a square quad each, and 20k particles meant 20k objects in sort, cull and the
blended pass.

## What changed

- Vulkan: `drawParticleBatches` (`VulkanRenderer.cpp`, "ParticleGraph sprites (gpu-driven step 10)"), drawn after the
  blended tail and before the debug lines, as GL's `DrawParticleGraphBatches`. Shaders `particle_sprite.vert/.frag`.
  All batches' instances go into one host-visible buffer per frame (pos3, size, t01 = `ParticleInstance`), one
  `vkCmdDraw(6, n)` per emitter. The extractor's `setParticleSpritesCapable` is on when the pipeline exists;
  `HE_PARTICLE_SPRITES=0` keeps the old billboard path as the A/B control.
- Decision: one fixed pipeline instead of a shader per config. `HE::generateParticleShaderSource` only ever emits
  `mix(start, end, t01)` of the config's colour and alpha, so they are push constants. The export-baked PPSD variants
  (GL/Metal) are not needed on Vulkan.
- The sprite writes colour only. With alpha blended into the scene target, GI-on frames showed a NaN that bloom
  spread into a black 102 px square for the first ~10 frames; the scene's alpha now stays the scene's.
- Vulkan and Metal: a scene holding nothing but sprites (Vulkan: also nothing but skinned meshes) no longer takes the
  sky-only exit.
- Witness `HE_DUMP_PARTICLETEST=N`: a still emitter with N sprites in a grid, age stepping across it.

## Verified (M5)

- `PARTICLETEST=200 TOD=15 DAYNIGHT=0 COVERAGE=0 FRAMES=10`: Vulkan against Metal 0 px ≥8 (max 4/255), against GL
  0 px ≥8 (max 4); Metal against GL max 1. Before (`HE_PARTICLE_SPRITES=0`) Vulkan drew square quads.
- With floor, boxes and GI (`SKINFLOOR=1 SKINTEST=3 CAMX=3 CAMY=3 CAMZ=0 PITCH=-15`): Vulkan vs Metal differs by the
  same 58.5k px ≥8 with and without the sprites (backend GI difference that predates this step); no black square.
- GPU time Vulkan (`GPUTIME=300`): 20000 sprites 5.57 ms vs 6.64 ms on the billboard path; 200 within noise.

## Not verified

- A textured particle material (the descriptor is the material's albedo set, same as the mesh path); the witness has
  no material.
- Which pass reads the scene target's alpha and makes the NaN; only avoided here, not found. Not older than this step
  as far as checked: a translucent glass cube (the transparent pipeline writes alpha = source alpha) in the same scene
  with GI on and `FRAMES=10` shows no black pixel.
- Other views: the world preview builds its own snapshot (its own extractor, billboard path), unaffected.

## PC gaps (Hive step 20)

- D3D11 and D3D12 still draw billboard objects (square, one object per particle). Port: the same fixed shader in
  HLSL, an instance buffer per frame, `setParticleSpritesCapable(true)`.

## Handoff

- Code: `VulkanRenderer.cpp` `createParticlePipeline` / `drawParticleBatches`, call next to `drawDebugLines`;
  extractor comments in `RenderExtractor.cpp` (particle section) updated.
- Next: step 11 (cluster build offline, new mesh format).
