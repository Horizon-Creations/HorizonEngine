# GPU-driven step 7: GPU culling and indirect draw (2026-12-12)

Topic 384, step 7. Mac only (Metal first, then Vulkan/MoltenVK; GL 4.1 has no compute and stays on the CPU path).
Spec (Hive step 2177): compute per view, frustum then two-pass HZB, compacted instance list and indirect arguments,
for the camera, every cascade, local layers, SSAO, GI pre-pass, velocity and the decal depth pre-pass. Translucent
stays in the RenderSorter. The CPU path stays as reference and A/B oracle (switch). Acceptance: pixels equal to the
CPU path up to rounding, CPU time for cull + sort + draw lists in scene d at least 5x lower than step 2's baseline.

## Plan (stages, each behind `HE_GPU_CULL=1`, default off until the last)

- **7a** sun cascades on Metal: the static mesh entities (`objects[0, meshObjectCount)`, the GPU scene table's rows)
  culled by a kernel, drawn indirect per mesh bucket. Done, below.
- **7b** camera: SSAO pre-pass and G-buffer draw the prefix indirect per (mesh, section, material) bucket; per-instance
  params and tint come from the tables (`GpuInstance::paramIndex`, `GpuInstanceExtra`), so a paramOverride entity
  joins its bucket instead of being a bucket of one. Only after 7b does the frame's CPU time fall: the camera cull of
  the prefix runs next to the shadow views today and the main thread waits for it (below).
- **7c** local shadow layers (skip entity per view), velocity, decal depth, GI pre-pass, forward opaque.
- **7d** two-pass HZB occlusion per view slot (reversed-Z, step 3).
- **7e** the same on Vulkan (MoltenVK reports multi-draw but no indirect count: one `vkCmdDrawIndexedIndirect` per
  bucket, counts written by the kernel).

Design choice: buckets are built on the CPU and kept across frames (rebuilt only when an object, a mesh's residency,
a material or the masked switch changes); per frame the CPU only writes the bucket's arguments with a zero count and
encodes one indirect draw per bucket. The kernel writes exactly what the existing instanced pipelines read (for the
shadow: `lightClip * model` per instance), so no new vertex shaders and no bindless are needed while a bucket has one
material. Bindless joins at 7b where buckets merge materials.

## 7a: done (Metal)

- `shadowCullKernel` (kUnlitMSL in `MetalRenderer.mm`): one thread per (instance, cascade), `Frustum::intersects`'s
  test with the CPU's planes (an invalid bound is visible), the visible ones appended per SIMD group (one atomic per
  bucket and group; per instance, 300k threads on two counters) into the bucket's slice, `clips[v] * model` written
  for `vertexShadowInstanced`. Indirect arguments: a shared buffer per frame, five uints per (cascade, bucket).
- `EncodeShadowMap`: buckets per mesh (`ShadowGpuCull`, `m_shadowGpu`), the CPU culls only `[meshObjectCount, n)`
  (`FrustumCuller::cull(..., first)`) plus `cpuPrefix` (Masked casters for the 6e path, meshes not resident: drawn as
  the placeholder cube by the CPU as before). Local layers stay on the CPU path. The table must belong to this walk
  (`m_gpuSceneWalk`), else the CPU path runs.
- `HE_GPU_CULL_VERIFY=1`: the CPU culls the same set and the kernel's count per cascade is compared when the frame
  completes.

Verified:
- Scene d with built-in meshes (100k entities, `gen_reference_world.py --count 100000 --extent 1500 --groups 100`,
  cam 0,25,90): GPU count = CPU count in every compared frame (821 / 3809 / 27350 per cascade), 0 mismatches.
- Fir witness with `HE_SHADOW_MASKED=0` (48 casters on the GPU): 118 px differ from the CPU path, max 18/255, 7 above
  8/255, at shadow edges; two CPU runs are bit-identical. The kernel's `clips * model` rounds differently from glm's.
  With masks on (24 firs on the CPU list, the rest on the GPU): bit-identical to the 6e frame.
- `test_culling` "objects below first", `test_foliage_cluster` source rule, culling and render-graph tests green.

- Bucket cache: with `HE_GPU_CULL_VERIFY=1` every kept frame also builds the list fresh and compares it (logs
  "stale bucket list (MISMATCH)"); none in scene d or the fir witness. Not exercised: a runtime mesh swap or
  `castsShadow` toggle (no witness scene changes one); the cache keys on the extractor's dirty list, which carries both.
- Scene d pixels: GPU vs CPU path 12686 px differ (max 114), CPU vs CPU control 12210 (max 110), same spread over
  the image. The editor frame is not repeatable run to run, so on scene d this only shows "no worse than noise";
  the bit-level check is the fir witness above.

Measured (scene d, editor, 3 alternating pairs, GPU shared with two simulator games; redo on a free GPU):
- fps 43.2 / 43.9 / 41.4 (CPU path) vs 47.0 / 47.9 / 47.3 (`HE_GPU_CULL=1`), +9 %.
- `Metal::EncodeShadowMap` 5.4 vs 5.2 ms; `Metal::ShadowGpuBuckets` 1.3 ms on a rebuild only, `ShadowGpuCull`
  (encode) 0.04 ms. `Metal::ShadowPrepare` stays about 4.7 ms: the camera cull of the 100k prefix runs in the
  same parallel block, 7b removes it.
- The whole-frame GPU timestamp first read about 85 vs 26 ms: an artefact. An empty one-thread compute encoder at
  the head of the CPU path's command buffer gave the same 94 ms at unchanged fps (43.2 vs 43.4), and the dispatch
  size did not move it (1 to 300k threads, 82-84 ms): the compute work starts while the last frame still renders.
  The frame timer now clamps a frame's start to the previous frame's end; after that 23.9 / 23.7 ms (CPU path) vs
  21.1 / 23.1 ms (`HE_GPU_CULL=1`). Per pass (detailed counters) the shadow pass is 2.4 vs 3.6 ms, kernel included.
- Kernel output: own private buffers (three in turn). In the shared upload ring a GPU write made every later
  pass reading the same chunk wait on the kernel.

## 7b: done (Metal, G-buffer)

- `EncodeInstanceCull` (one dispatch for any set of views, `stride` 1 = shadow mvp, 2 = {mvp, model}); the shadow
  cascades and the camera call it. `instanceCullKernel` is the former shadow kernel with the stride.
- `EncodeCameraGpuCull`, encoded in `EncodeFrame` right before the G-buffer pass opens: buckets per (mesh, material,
  tint, receives shadow) over the static prefix, kept across frames like the shadow's (rebuilt on dirty objects,
  tables, residency, or a bucket's material turning custom/translucent). Only what the CPU loop draws with
  `m_gbufferInstancedPipeline` joins: built-in material, opaque with the tint, no sections, no per-entity params, no
  landscape piece, mesh resident. Frustum planes from `projection * view` (the CPU camera cull), slots written with
  the jittered raster matrix.
- `EncodeGBuffer`: when this walk's and this matrix's list exists, the bucket objects leave the CPU list
  (`m_gbSorted`) and each bucket is one indirect draw with the binds of the CPU's instanced draw, resolved from one
  object of the bucket. The CPU camera cull still runs for every other pass (forward, translucent, velocity, GI,
  SSAO pre-pass); the forward path is unchanged.

Verified:
- Game witness with 600 built-in cylinders/spheres under the firs (`W.hescene` + root entity; without an explicit root
  entity more than about 45 added entities break the frame on both paths, see the memory note on cell witnesses):
  CPU vs CPU bit-identical, GPU vs CPU 536 px (max 20/255, 10 above 8), GPU vs GPU 99 px (max 6): overlapping shapes
  draw in kernel append order, so depth ties at intersections vary run to run, plus the kernel's mvp rounding.
  Camera count GPU = CPU (463 of 600); no bucket MISMATCH.
- Scene d: camera 100000 = 100000, shadow cascades equal, no MISMATCH over 260 frames.
- Fir-only witness: the firs use graph materials, no camera bucket; frame bit-identical to the shadow-only GPU frame.

Measured (scene d, 3 alternating pairs, GPU still shared with the simulator games): fps 42.9 / 43.4 / 43.0 (CPU path)
vs 47.2 / 46.2 / 49.5 (`HE_GPU_CULL=1`, cascades + G-buffer), cpu_p50 23.3 vs 20.7 ms, gpu_p50 23.5 vs 21.6 ms.
`Metal::CameraGpuCull` 0.02 ms on a kept frame.

Not converted yet (7c): the CPU camera cull itself (every other pass reads `m_sortedIndices`), local shadow layers,
velocity, decal depth, GI pre-pass, forward opaque. Until they are, the frame's CPU gain is the G-buffer's instance
upload and the cascades' cull, not the camera cull.

## 7c: velocity done (Metal)

- `instanceCullKernel` writes `stride` matrices `clips[v * stride + j] * model`, the third with `prevWorld`; the
  G-buffer passes {raster, identity} (identity * model is exact, frame unchanged).
- `EncodeVelocity` (TAA / MetalFX): this frame's G-buffer buckets are culled again with {jittered, clean, previous
  viewProj} before the pass opens and drawn indirect with `velocityVertexInstanced`; their objects leave the CPU
  loop. `prevWorld` is last frame's model; the CPU map holds the model of the last frame the object was drawn, so an
  object that moved while off screen streaks on the CPU path and not here.
- The kernel lists rotate over six buffers now (two passes per frame can cull the same buckets).

Verified: scene d with `AntiAliasing=3`, velocity count GPU = CPU (100000) every compared frame, no MISMATCH.
Not verified at pixel level: Metal has no velocity dump (Vulkan/D3D12 have `HE_TAA_VELOCITY_RAW`), the game witness
cannot switch to TAA without a pak, the editor frame is not repeatable.
Measured (scene d, TAA, 2 alternating pairs, contaminated GPU): gpu_p50 38.1 / 38.2 vs 31.0 / 32.0 ms, cpu_p50
36.4 / 36.2 vs 30.7 / 31.5 ms (the CPU path drew the velocity of 100k objects one draw each).

## 7c: GI pre-pass done (Metal)

- `UpdateCameraGpuBuckets` (split out of `EncodeCameraGpuCull`): builds or keeps the camera buckets once per walk; the
  GI shadow pre-pass (runs before the G-buffer) asks it, culls the buckets with {unjittered raster, identity} and
  draws them indirect with `m_giGBufInstancedPipeline`; their objects leave its CPU batch list.
- Verified: scene d with `GlobalIlluminationEnabled=true`, GI pre-pass count GPU = CPU (26460), no MISMATCH. Not at
  pixel level (the game witness cannot turn GI on without a pak; editor frames are not repeatable).

## 7c: CPU camera cull drops the bucketed meshes (Metal)

- `m_cameraPrefixOnGpu` (set per frame after the GPU scene upload): deferred path and camera buckets ready. Then
  `CullCameraObjectsFresh` culls only past the prefix plus the prefix objects that stay on the CPU (`cpuPrefix`,
  frustum test with the same bounds); the cull cache keys on the flag.
- A camera pass that cannot take its GPU route this frame calls `CameraPrefixToCpu()`: the flag drops and the cull
  runs again over everything. Callers: G-buffer gate, velocity, GI pre-pass, SSAO forward pre-pass, forward scene.
  So a missing pipeline or a failed upload costs a re-cull, never a missing object.
- Emptiness checks use `CameraHasGeometry()`; `visible` in the stats adds the GPU's count of a completed frame.

Verified: built-in witness (600 meshes left to the GPU, log line), GPU-drop vs GPU-keep 91 px max 6 (the GPU-vs-GPU
noise is 95 px max 8); camera and velocity counts equal on scene d with TAA; tests green.
Fixed after review: `UpdateCameraGpuBuckets` no longer extracts (a pass asking at another aspect would start a walk
the GPU scene had not uploaded); `CameraPrefixToCpu` also drops the occlusion cache, which held no prefix object.
With occlusion culling on, the bucketed meshes are neither occluders nor occlusion-culled until 7d.
Open finding: at cc4206bc4 a witness run with `HE_GPU_CULL_VERIFY=1` differed from one without by ~16k px (cloud
reflections on the spheres); at f0ea0c363 verify on vs off is 82 px, max 16. Cause not found (GI was off there, so
the extract change is not proven to be it).
GI pre-pass verified in steady state: scene d with `HE_GI_CASTER_RANGE=100000`, GPU = CPU = 100000 at frames
120/240/360, no MISMATCH. Without it the editor's camera sits ~3.7 km from the field after the scene opens (the
`--cam` of he_perf_capture does not hold for this scene), every caster is past the 500 m GI range, no TLAS is built
and the GI pass returns early: a test-setup trap, not a bug. All scene d numbers in this doc are from that camera
(the whole field in view).
Measured (scene d, 2 alternating pairs, contaminated GPU): cpu_p50 23.1 / 22.3 -> 20.1 / 16.1 ms, gpu_p50
23.3 / 22.6 -> 21.0 / 20.4 ms, fps 44 / 35 -> 50 / 49.

## Clean-GPU measurement (step 7 as of 5d0f06827)

Scene d (100k static meshes, the auto-framed camera, whole field in view), editor, 3 alternating pairs, nothing else on
the GPU: cpu_p50 11.80 / 12.05 / 11.83 -> 9.84 / 9.85 / 9.79 ms, gpu_p50 14.75 / 14.75 / 14.73 -> 14.40 / 14.41 /
14.39 ms, fps 67.6 / 67.8 / 68.1 -> 69.3 / 69.1 / 68.9. The CPU gain is the culling and the per-object draws gone;
the frame is now GPU-bound, so fps moves little.

## 7d: two-phase Hi-Z occlusion (Metal)

Switch: the project's occlusion culling setting (`OcclusionCulling`, the one `OcclusionCuller` uses for the objects past
the prefix), with `HE_GPU_CULL=1`. All of it runs before the G-buffer pass opens, so the tile-mode single pass stays
as it is (`EncodeCameraHiZ`, called from `EncodeCameraGpuCull`):
1. Phase 1 (`instanceCullKernel` mode 1, ring 3): in the frustum, visible after last frame's test (`visBuf`, a uint
   per instance), and at least 1/20 of the screen on its larger side. Drawn depth-only (`m_shadowInstancedPipeline`)
   into `m_hizDepth` with this frame's transforms and jittered raster matrix.
2. The pyramid `m_hizTex` (R32Float, full mip chain): level 0 the depth, each level the min (reversed-Z farthest) of
   2 x 2 plus the odd edge row/column (`hizCopyKernel`, `hizReduceKernel`).
3. Phase 2 (mode 2, the G-buffer's list): everything in the frustum against the pyramid (`heHizVisible`: nearest
   box depth >= farthest pyramid depth over the box's rectangle at the level where it spans <= 2 x 2 texels; a box
   crossing the near plane is visible); writes `visBuf` for the next frame.
Correctness never depends on the history: phase 2 tests every object, the history only picks the occluders, so a
camera cut, a resize or a rebuilt bucket list (all reset `visBuf` to 0) cost occlusion for a frame, never an object.
Velocity and the GI pre-pass stay frustum-only (their depth test hides the extras; the GI pass runs before any
current-frame depth). Shadows stay frustum-only. The kernel lists rotate per ring now (4 rings x 3).
Verify: mode 1/2 report GPU <= CPU frustum count (MISMATCH only when more).

The box rectangle keeps one pixel of margin on each side (as `OcclusionCuller` does): without it one pixel of
the witness lost an object seen at its very edge.

**SSAO pre-pass gap (found while checking 7d).** In the tile mode SSAO runs before the single pass with its own
geometry pre-pass, which drew the CPU list and so handed the prefix back to the CPU every frame
(`CameraPrefixToCpu`): the CPU camera cull drop of 7c was never active there. The pre-pass now culls the buckets
itself (ring 4, `{mvp, modelView}` plain or the model for the MRT reflection variant) and draws them indirect. The 7
pixels that "occlusion on" changed in the occluder witness were this: the CPU `OcclusionCuller`'s list in the AO
pre-pass (same 7 with `HE_GPU_CULL=0`).

Verified (game witness, `W.hescene.occ` = built-in field + a 10 x 8 m slab, and `W.hescene.builtin`):
* Hi-Z on vs off: 60 px differ, max 5 (slab); 102 px, max 6 (no slab): GPU noise level, nothing > 8.
  30 of 464 culled by Hi-Z with the slab; verify: no MISMATCH, SSAO pre-pass counts equal the CPU's.
* Hand-back per frame gone (temporary log, removed); `HE_GPU_CULL=0` occlusion on vs off: 0 px.
* Worst-case stale history (a temporary hook filled `visBuf` with ones every frame, removed): same image as fresh
  history. The history only picks occluders, which are real geometry of this frame.
* Raster state: the G-buffer sets no cull mode, nor does the depth pass; `vertexShadowInstanced` is a plain mvp.
Not tested: a moving camera on hardware (history-independent by construction, see above).

Measured, scene d (free GPU, nothing occluded there; cpu/gpu p50 ms):
| | occlusion off | occlusion on |
|---|---|---|
| `HE_GPU_CULL=0` | 11.72 / 14.74 | 13.68 / 14.74 |
| `HE_GPU_CULL=1` | 8.68 / 14.51 | 8.89 / 14.76 |
Without the occluder size rule (1/20 of the screen) the depth pass cost +6.9 ms GPU (a second geometry pass of
100k small meshes). Only the cost is measured: scene d hides nothing, so the gain is untested beyond the witness count.
Limits: a field of only small objects gets no occluders; the editor's viewport and game view at different sizes
would recreate the Hi-Z textures per call (one view per frame today).

## 7c: local shadow layers (Metal)

The point/spot layers join the cascades' dispatch (`gpuView` numbers the GPU views; one `EncodeInstanceCull` for all).
A layer whose light sits on a bucketed mesh stays on the CPU path: the kernel has no skip entity, and
`batchDepthCasters` keeps the light's own mesh out of its map. Witness `W.hescene.lights` (built-in field + a shadowed
spot and point light): 10 views on the GPU, every count equal to the CPU's (verify); GPU vs CPU 545 px, max 17, the
same noise as without the lights (523 px). Not converted: the decal depth pre-pass (Metal has none; deferred decals are
still open) and the forward opaque pass (Metal's forward path is the fallback; it hands the prefix back).

## Kernel: one thread per instance (Metal and Vulkan)

The cull kernel ran one thread per (instance, view); it now runs one per instance and loops over the views, so the
instance record and its model matrix are read once (`instanceCullKernel` in `MetalRenderer.mm`, `inst_cull.comp`).
Metal Shadow pass GPU with the GPU cull 0.69 -> 0.43 ms (CPU cull: 0.04 ms, the draws are the same; the rest is
the indirect draws' and the compute pass' fixed cost). Images: lights witness 520 px, max 17 vs CPU (before 545/17).
The occluder witness has one pixel (751,246) that reads 16 in some runs and 0 in others with the same setting
(bisecting the culled range gave 0 for the full range and 16 for a sub-range); no object Hi-Z drops covers it
(temporary hook listed every frustum-visible box around it: all visible, removed). Run-to-run noise at a fir edge.

## 7e: Vulkan shadow pass (MoltenVK)

`inst_cull.comp` (bindings: instances, bucketOf, planes, args, out, clips; push `{instances, buckets, views}`) writes
`{clip*model, model}` per (view, survivor) into the per-frame out buffer; `drawDepthLayer` binds
`m_shadowInstancedPipeline` with that buffer at binding 1 and draws one `vkCmdDrawIndexedIndirect` per bucket
(no indirect count on MoltenVK; `drawIndirectFirstInstance` is enabled for the bucket's slice start).
Buckets, rebuild rules and skip-blocked local layers as on Metal (`GpuCullBuckets m_shadowGpu`). The CPU side keeps
the rest: `ShadowViewCpu::first` skips the prefix, `extra` lists prefix objects the GPU does not take (masked, not
resident). `uploadGpuScene` runs once per walk (`m_gpuSceneWalk`) and is called in `EncodeShadowMap`.
Verified: `W.hescene.lights` with `HE_GPU_CULL_VERIFY=1`: 10 views, every count equal, GPU vs CPU 198 px, max 4.
Measured scene d: Shadow pass GPU 0.16 ms; frame cpu p50 15.16 (`HE_GPU_CULL=0`) vs 15.33 ms: no CPU gain yet,
Vulkan's shadow views were already culled side by side and its camera passes still cull on the CPU.
Limits: one cull per recording (`m_instCullSerial`); a second window recording in the same frame shares the
per-frame buffers and takes the CPU path.

## 7e: Vulkan camera passes (MoltenVK)

Every camera pass of the HDR viewport frame draws the bucketed static meshes from a GPU cull of its own (`CullRing`,
`GpuCullBuckets::ring[kCullRings]`: 0 scene/G-buffer, 1 GI pre-pass, 2 SSAO pre-pass, 3 decal depth; per frame in
flight, descriptor sets allocated lazily). Buckets as on Metal (`updateCameraGpuBuckets`: mesh, material, tint, shadow
opt-out; built-in opaque materials only, `drawDCVk`'s own test, AO contributors; the rest is `cpuPrefix`). The CPU
camera cull leaves them out (`FrameCull::cullCamera(..., first, extra)`, variant 1). Routes:
* scene/G-buffer: ring 0 is culled before the HDR pass opens (after the fog compute) with the jittered matrix;
  `DrawScene` checks the matrix and the pipeline, then `drawGpuBuckets` sends each bucket through `drawDCVk` with its
  representative's draw call, which binds the material and draws `vkCmdDrawIndexedIndirect` with the built-in instanced
  pipeline (`m_sceneInstancedPipeline[HDR]` / `m_gbufInstancedPipeline`), before the opaque list.
* GI pre-pass `{vp, model}` (`m_giGBufInstancedPipe`); SSAO pre-pass `{vp, view}` (`m_ssaoPosInstancedPipeline`) or the
  reflection MRT twin (model second, one ring slot of `{viewProj, view}`; past `k_ssrMaxPrepassDraws` it is skipped like
  the CPU loop's draws); decal depth `{camClip, model}` (`m_camDepthInstancedPipeline`, buckets with opacity 1 only, the
  loop's rule).
* velocity: with the static velocity (default) only what moved needs a draw: the bucketed meshes in `dirtyObjects`
  whose GPU-scene `prevWorld` differs from `world` (a new entity in the slot starts at rest, the loop's "first seen");
  without it (`HE_TAA_STATICVEL=0`) the pass hands the prefix back.
A pass that cannot take its route calls `cameraPrefixToCpu()`. Non-HDR frames, previews and captures keep the CPU path.
Verified (game witness, Vulkan, `HE_GPU_CULL_VERIFY=1`): camera and SSAO counts equal the CPU's (463 of 600), no
MISMATCH; GPU vs CPU deferred 1102 px, max 35; forward 1303 px, max 45; GPU vs GPU 4 px, max 1 and CPU vs CPU 0 px.
Per pass (a temporary hook handed one ring back, which hands every later pass back too; removed): SSAO pre-pass on
the CPU = 0 px, so nothing before it differs; scene ring on the CPU (SSAO still GPU) = 763 px, max 8: the SSAO
pre-pass's share; the rest (max 35) is the scene pass. Velocity on the CPU (`HE_TAA_STATICVEL=0`, both sides) still
1112 px. Both passes draw the same instances (counts equal); the diffs are not on geometric edges (local gradient at
the diffs = random pixels). Likely, not proven: the per-instance matrix made on the GPU rounds differently from the
CPU's, which moves depth by ULPs and flips shadow/AO comparisons; the order of instances in a bucket (atomics) also
differs from the CPU's sorted order. Metal's reference noise for the same switch was 520 px, max 17.
Measured scene d (cpu/gpu p50 ms, two runs each, consistent): `HE_GPU_CULL=0` 15.23 / 15.18, `=1` 15.97 / 15.97, i.e.
**on Vulkan `HE_GPU_CULL=1` is a net frame-time loss in scene d (64.5 -> 62.3 fps)**: the frame is GPU-bound. The
CPU work drops (detailed: Scene 13.9 -> 3.5, SSAO 7.8 -> 0.07, GBuffer 1.7 -> 0, record 1.5 -> 0, cull 0.28 -> 0.005)
and the CPU waits instead (WaitFrame 10.8 ms). GPU +0.8 ms (detailed, one run each): Shadow 0.02 -> 0.28, GBuffer
+0.22, Scene +0.26, SSAO +0.01; with the shadow pass alone back on the CPU (temporary hook, one run) the frame GPU
was 15.94 -> 15.72, so the shadow cull is about 0.2 ms of it, the rest the indirect draws of the camera passes.

## 7d on Vulkan: two-phase Hi-Z

Metal's scheme (above), switch `OcclusionCulling` (`SetOcclusionCullingSettings`, new on Vulkan; there is no CPU
`OcclusionCuller` there, the objects past the prefix stay frustum-only). `encodeCameraHiZ`, from `cullCameraRing` for
ring 0 only: phase 1 = `inst_cull.comp` mode 1 on ring 4, drawn depth-only with `m_camDepthInstancedPipeline` into
`m_hiz.depth` (`m_shadowPass`, clear 0); the pyramid `m_hiz.pyr` (R32F, full chain, kept in GENERAL) by
`hiz_reduce.comp` (copy, then 2 x 2 + odd edge min per level, one fixed descriptor set per level, a barrier between
levels); ring 0 culls with mode 2 against it and writes `vis` (host-visible, reset with a fresh buffer whenever the
bucket list is rebuilt). Mode 0 binds the bucket list and the white texture as dummies. Verify: mode 1/2 MISMATCH
only when the GPU counts more than the CPU's frustum.
Verified (game witness, Vulkan, `HE_GPU_CULL=1 HE_GPU_CULL_VERIFY=1`, Hi-Z on vs off): `W.hescene.occ` 32 of 464
culled by Hi-Z, 14 px differ, max 1; `W.hescene.builtin` none culled, 54 px, max 6, deterministic (two runs on:
0 px); no MISMATCH. With `HE_GPU_CULL=0` the switch changes nothing (0 px).
Measured scene d (nothing occluded, cpu/gpu p50 ms, two interleaved runs each): off 15.97 / 15.97, on 16.19 / 16.19:
+0.22 ms GPU for the occluder depth pass and the pyramid at 2560 x 1440.

## Real materials in the camera buckets (Metal and Vulkan)

Until here the camera buckets took built-in opaque materials only: Präsi bucketed 0 of 81 static meshes, scene d
with the Präsi palette (`scene_d_100k.hescene`) 0 of 100000. Now a bucket is what one set of draws of the CPU loop
shares: mesh, material, tint, shadow opt-out, section table, per-entity params (`paramOverride`). A material qualifies
when it is built-in or a graph material with a G-buffer variant (Masked and WPO included), opaque with the tint, the
twin switch on (`HE_GRAPH_INSTANCING`). Translucent, no G-buffer variant, landscape pieces and `!contributesAO` stay CPU.

* Draws: at a rebuild `GeometryPass` runs on each bucket's representative (`GpuCullBuckets::draws`); each draw carries
  `DrawCall::gpuArgs`. The G-buffer/scene loop draws them like any draw of their material (all binds the CPU's), only
  the instances and the count come from the cull: Metal `drawGBuffer` + `drawGpuArgs`, Vulkan `drawDCVk` +
  `drawGpuIndirect`. The depth-only passes keep one whole-mesh indirect draw per bucket: their CPU loops draw every
  object plain, whatever its material.
* Sections: one argument entry per section draw (`secArgs`), its index range over the bucket's list; the count is
  copied from the bucket's entry after the cull (Metal one blit per section, Vulkan one `vkCmdCopyBuffer`).
* Guard: a bucket draw that finds no instanced pipeline is skipped with one error log, never drawn per instance from a
  list it does not have (the rules keep it from happening; a failed twin build is the case).

Counts (`HE_GPU_CULL_VERIFY=1`): Präsi 75 of 79 static meshes in 40 buckets, scene d 100000 in 48 buckets, on both
backends, no MISMATCH. Pixel A/B: 16 editor witnesses (`he_shot`: sections, section override, graph sphere, noise-graph
cube, matte graph sphere on the SSR floor, instancing, shadow casters, decals, SSR, GI reflections, TAA, motion blur,
tile world), CPU twice as the control vs `HE_GPU_CULL=1`, both backends: on the objects equal (noise cube 0 px, matte
cube 0 px) or within the control (the time-driven graph sphere, the reflecting matte sphere); the rest of the diff is
in the animated sky, as in the control. A Präsi pixel A/B was not possible: an editor view placed at the static meshes
renders a black sky and no meshes on the CPU path as well (not followed further).

Scene d, Präsi palette, pinned view, Metal detailed (150 frames, the scopes of the acceptance table below):
ShadowPrepare 2.11 -> 0.11, RenderGraph::record 1.73 -> 0, EncodeSSAO 0.63 -> 0.04, FrustumCuller 0.21 -> 0,
RefineBounds 0.93 / 0.91, ShadowMaskedFlags 0.35 / 0.35, GPU culls + bucket draws 0 -> 0.10: **sum 5.97 -> 1.52 ms**.
GPU equal (G-buffer 52.5 / 51.5, SSAO 49.5 / 49.6, shadow 41.6 / 41.9); the frame is GPU-bound at 140 ms, three
alternating pairs 140.9 / 140.9 / 140.8 -> 140.3 / 140.3 / 140.2 ms. Vulkan (MoltenVK): Scene 11.7 -> 3.4, Submit
3.3 -> 0.5, GBuffer 2.8 -> 0.1, SSAO 2.5 -> 0.04, record 1.7 -> 0 ms CPU; GPU G-buffer / SSAO / shadow equal, the
Scene timer +1.5 ms (the cull dispatches), frame 144.2 -> 144.5 ms.

Measuring trap: the Präsi copy's `Saved/EditorView.json` wins over `--cam`, and every editor start shifted the saved
view by 50 m (156 -> 206 -> ... -> 606). Runs on the Präsi copy before this section looked from wherever the last run
left the camera, so their pairs are not comparable. Now the view is written before and after every run.

## Masked shadow casters on the GPU (Metal and Vulkan)

The shadow buckets left Masked casters (step 6e) on the CPU list. Now a Masked caster's bucket is keyed by mesh,
materials (section table) and params, and draws through its material's mask pipeline over the cull's list; a part
without a mask uses the plain depth twin. The mask pipeline reads {mvp, model} per instance: Metal's shadow cull then
writes two matrices per instance (`vertexShadowInstanced2` reads the first), Vulkan's already did. A masked section
mesh reads its own argument entries (per view and section, count copied after the cull), as the camera buckets do.

- Fir witness (game, `W.hescene`, 24 firs with masked twig sections), frame 650: Metal and Vulkan 48 of 48 casters on
  the GPU (2 buckets, 0 on the CPU), no MISMATCH. Isolated (both runs `HE_GPU_CULL=1`, only the masked casters moved
  to the CPU list by a local switch): Metal 592 px above 8/255 (max 50), Vulkan 37 px (max 33), single pixels along
  needle shadow edges; a repeated GPU run is bit-identical. Whole-path A/B (`HE_GPU_CULL` 0 vs 1, camera buckets
  included): Metal 1641 px above 8/255 (max 134), Vulkan 185 px (max 40).
- Scene d (Präsi palette, pinned view): Metal `EncodeShadowMap` 2.62 -> 0.57 ms CPU, `ShadowPrepare` 2.02 -> 0.08 ms,
  GPU shadow 37.1 / 37.4 ms; Vulkan shadow scope 0.44 ms CPU, GPU 37.4 ms. `ShadowMaskedFlags` (0.34 ms) still runs
  every frame: the flags decide the buckets.

## Scene-open warmup: meshes, twins, shadow cut-outs (Metal, Vulkan, GL 4.1)

Asked for by Connor: prepare materials, meshes and shaders when a scene opens. `WarmupMaterials` already built each
graph material's forward, blended and G-buffer pipeline behind the splash (`warmupWorldMaterials`), not the
instanced twins (Metal skips a batch whose twin is still compiling: read from the draw loops, not observed in a
capture), the bindless G-buffer variants, nor a Masked caster's shadow cut-out. Those are built there now, also for a
material whose forward pipeline is already warm. Meshes get their own `IRenderer::WarmupMeshes`, called from the
scene open only: the streaming polls (`pollAsyncResults` in editor and game) hand `WarmupMaterials` every id that
arrived, and uploading all of those meshes there would break their time budget.

Präsi copy, hidden window: 152 meshes uploaded behind the splash on all three (one later upload, the built-in quad).
Splash cost: Metal warmup 549 -> 587 ms; GL 4.1 1161 ms (no earlier GL number: that run hung, see below). Vulkan's
warmup is queued into the first `DrawScene` (its pipelines need that frame's pass), so its splash does not wait; its
first two frames 474 + 420 ms before, 418 + 352 ms now. No measured win in steady frames (none was expected).
A visible-window GL run while the display sleeps hangs in `Cocoa_GL_SwapWindow` (vsync): `HE_HIDDEN_WINDOW=1`.

## Acceptance: CPU cull + sort + draw-list (Metal)

The plan names scene (a) (1M plants on the old single landscape). On this branch scene (a) draws nothing: the old
landscape kind is no longer drawn since the one-system landscape (log: "a landscape of the old single kind"), the
editor's conversion keeps no foliage (counters: 0 objects, 1 draw). Its cull cost was foliage clusters anyway, which
the GPU cull does not take (step 18). Measured instead on scene (d), 100k static meshes, the scene the GPU cull is
for, against the step 2 baseline (`docs/perf-audit/raw-gpu-driven-step2/d-after-1.summary.json`, taken with another
editor holding the GPU; CPU scopes are what is compared). Median ms per frame, detailed capture, 150 frames:

| scope | step 2 | `HE_GPU_CULL=0` | `=1` |
|---|---|---|---|
| Metal::ShadowPrepare | 5.19 | 4.40 | 0.07 |
| RenderGraph::record | 4.77 | 1.59 | 0.00 |
| Metal::EncodeSSAO | 2.73 | 1.78 | 0.03 |
| FrustumCuller::cull + CullCameraObjects::reuse | 0.23 | 0.16 | 0.01 |
| Metal::RefineBounds | 1.00 | 0.85 | 0.85 |
| Metal::ShadowMaskedFlags | - | 0.31 | 0.32 |
| ShadowInstanceMvp / Shadow+CameraGpuCull | 0.09 | 0 | 0.03 |
| **sum** | **14.0** | **9.1** | **1.3** |

10.6x below the step 2 baseline with the bounds refinement and the masked flags in (both still run: the GPU scene
uploads the refined bounds). `RenderGraph::record` walks the CPU's sorted list, which holds no bucketed mesh any more.
Vulkan: not yet (see 7e). The occluder witness pixel (751,246): 8 runs each, Hi-Z on 0 x 16, Hi-Z off 1 x 16: noise.

## Handoff

**Done (Mac):** Metal 7a-7d, Vulkan/MoltenVK 7a-7e incl. Hi-Z, real materials in the camera buckets (graph,
masked, WPO, sections, per-entity params) and Masked shadow casters in the shadow buckets (sections above). GL 4.1 keeps the CPU path by plan
(`docs/gpu-driven-analyse-2026-12-08.md` line 168: no compute in 4.1). Default stays `HE_GPU_CULL=0`.

Where:
* Metal: `instanceCullKernel` `MetalRenderer.mm:537`; `UpdateCameraGpuBuckets` (bucket rules, `draws`, `secArgs`),
  `EncodeCameraGpuCull` (section blits), `EncodeGBuffer` (`drawGBuffer` runs the graph's list, then the buckets').
* Vulkan: `shaders/inst_cull.comp`, `shaders/hiz_reduce.comp`; `VulkanRenderer.cpp` `updateCameraGpuBuckets`,
  `cullCameraRing` (section copies), `drawDCVk`/`drawGpuIndirect`/`drawGpuBuckets` in the scene recording; rings in
  `VulkanRenderer.h` (`CullRing`, `kCullRings = 5`, `HiZ`, `GpuCullBuckets::draws/secArgs/secBuf`).
* Shared: `DrawCall::gpuArgs` (`CommandBuffer.h`), `FrameCull::cullCamera(..., first, extra)` / `cullPast`.

Verified: counts with `HE_GPU_CULL_VERIFY=1` (Präsi, scene d, fir witness, both backends, no MISMATCH), the 16 editor
witnesses and the masked fir witness on both backends, perf on scene d with a pinned view, `he_tests` cull/rendergraph/gpu/foliage/instancing/section filter
(178 cases) plus the source-guard files green.
Gate (factor 5 on CPU cull + sort + draw lists): measured against the step-2 baseline on built-in scene d (14.0 ->
1.3 ms, 10.6x). On the Präsi palette the same scopes, CPU path vs GPU path in one build, go 5.97 -> 1.52 ms (3.9x);
what remains is `RefineBounds` (0.91) and `ShadowMaskedFlags` (0.35), which both paths run (the GPU scene's bounds
and the masked flags feed the buckets); since the masked buckets `EncodeShadowMap` adds 2.62 -> 0.57 ms on top.
Not verified: a Präsi pixel A/B (see above); a moving camera on hardware with Hi-Z; the cause of Vulkan's GPU-vs-CPU
pixel diffs on the game witness (SSAO pre-pass + scene pass, likely rounding/order); anything on Windows, D3D11,
D3D12, GL 4.5 or a non-Apple Vulkan driver.

PC gaps (Hive step 20): D3D11, D3D12 and GL 4.5 have no GPU cull at all (CPU path); Vulkan's routes have only run on
MoltenVK; `drawIndirectFirstInstance` missing means CPU path (logged once). Vulkan's cull dispatches cost the GPU
1.5 ms in scene d on MoltenVK; on a desktop GPU it needs its own measurement.

Next steps in order:
1. Step 8 (foliage and landscape in the GPU path): clusters and landscape are CPU today. Witness: Präsi copy (50k
   plants) and Präsi with every layer's density x20 (1M plants). Its first baseline (Metal 6.6 fps, shadow pass 115 of
   142 ms GPU) was taken before the view was pinned: measure again with `pin_run`-style fixed `EditorView.json`.
2. Cut Vulkan's cull cost (+1.5 ms GPU in scene d) before `HE_GPU_CULL=1` becomes Vulkan's default.
3. Flip the default only after the backends match pixels and the CPU gate holds on each.
