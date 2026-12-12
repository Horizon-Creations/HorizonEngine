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

## Handoff

Next steps in order:
1. Clean-GPU measurement of 6e and 7a (fps, detailed passes), then 7b (camera SSAO pre-pass + G-buffer) on Metal.
2. Keep the CPU path as `HE_GPU_CULL=0`; the default flips only after 7b-7d match pixels and the CPU gate holds.
