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

Measured (contaminated GPU, two simulator games at 92-99 %; redo on a free GPU):
- CPU: the cascades' cull and sort of the prefix are gone; `Metal::ShadowGpuBuckets` 1.3 ms on a rebuild, 0 on a kept
  frame; `Metal::ShadowGpuCull` (encode) 0.04 ms. `Metal::ShadowPrepare` stays about 4 ms because the camera cull of
  the 100k prefix runs in the same parallel block (7b removes it).
- GPU, detailed counters: Shadow 2.4 ms (CPU path) vs 3.6 ms (kernel included), total 29.9 vs 28.4 ms. The
  whole-frame timestamp reads 22 vs 80 ms but fps does not follow (44 vs 41, run spread 44-55): the command buffer's
  GPU start moves with the compute encoder at its head. Not trusted until measured on a free GPU.

## Handoff

Next steps in order:
1. Clean-GPU measurement of 6e and 7a (fps, detailed passes), then 7b (camera SSAO pre-pass + G-buffer) on Metal.
2. Keep the CPU path as `HE_GPU_CULL=0`; the default flips only after 7b-7d match pixels and the CPU gate holds.
