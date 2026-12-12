# GPU-driven rendering, step 8: foliage and landscape in the GPU path (2026-12-12)

Spec: Hive topic 384, step 8 (analysis doc §6 "Schritt 10"). Mac only (Metal, Vulkan/MoltenVK; GL 4.1 keeps the CPU
cluster path as the reference).

## Baseline (Präsi copy, every layer's density x20 = 1M plants, pinned editor view, Metal, hidden window)

`pin_run.sh` (restores `Saved/EditorView.json` around each run), warmup 300, 100 frames, `--detailed`.

| Run | fps | GPU p50 | `ExtractFoliage` (main thread) |
|---|---|---|---|
| foliage replay on (default), `HE_GPU_CULL=1` | 9.6 | 102 ms | ~0 (the standing camera replays the extract) |
| replay off (`HE_FOLIAGE_MEMO=0`), `HE_GPU_CULL=0` | 8.5 | 98.7 ms | 8.16 ms: straddlers 6.35, emit clusters 1.77 |
| replay off, `HE_GPU_CULL=1` | 8.4 | 98.7 ms | 8.11 ms (the same: clusters stay on the CPU path) |

The frame is GPU-bound (shadow 41, G-buffer 29, SSAO 16 ms at x20). The acceptance is CPU-side: 0 CPU matrix writes
per pass at 1M plants, at most 16 B per plant on the GPU. The per-pass matrix products (`forSpanInstances`,
`UploadMvpModel`, the depth runs) run on the job workers and do not show in the main-thread scopes above.

## 8a/8b: foliage drawn from a GPU store (Metal)

- **Store** (`FoliageStore::pose`, 8a): 16 B per plant, `{x, y, z, yaw 16 bits | scale half}`; `local` is built from it, so
  the pose rebuilds every stored matrix bit for bit (test in `test_foliage_cluster.cpp`).
- **Extract** (`FoliageExtract.cpp`): with `RenderWorld::foliageGpuWanted` (the backend says it can) a layer is offered as
  a candidate (a `FoliageGpuLayer` record without jobs, still drawn as clusters). Once the backend put its store in
  `foliageGpuEligible`, the layer is planned only: one `FoliageGpuJob` per bucket in range (whole: its level and
  `keep`; straddler: level -1, `keep` per level). No plant reaches the CPU. `foliageGpu` is cleared per extract (the
  incremental walk keeps the RenderWorld: without that every walk appended the layer again).
- **Metal** (`MetalRenderer.mm`): `PrepareFoliageGpu` (per frame, after the camera buckets) makes candidates eligible
  once mesh, material (opaque or Masked) and pipelines are ready, builds drawn layers' pipelines blocking (no fallback
  inside a frame), uploads each store's poses once (evicted after 240 unused frames) and runs the camera cull.
  `EncodeFoliageCull`: per-job view mask from the CPU box test, `foliageCullKernel` (one threadgroup per job, plain
  level from the plant's screen size, then thinning), SIMD-aggregated append into a private list per (view, slot).
  Twins in every pass: G-buffer (`gbDraws`, `gpuArgs >= kFoliageGpuArgs`), shadow (all cascades and local layers in one
  cull, Masked via the foliage mask twin), SSAO pre-pass, GI pre-pass, velocity.
- Switches: `HE_GPU_CULL=1` (and `HE_FOLIAGE_GPU=0` keeps the clusters), `HE_GPU_CULL_VERIFY=1` recounts per view and
  level on the CPU (`... N off by level`, MISMATCH above max(4, n/10000)).

### Verified (Metal, M5)

- Tests: foliage/cull/instancing set 278 cases green; new: GPU records are one per layer and frame, and their jobs pick
  exactly the plants the clusters drew (positions within 1 mm).
- Pixel A/B (`ab10.sh`: he_shot, CPU clusters twice vs GPU, `HE_FOLIAGE_TEST` field): graph, wind, masked, TAA, GI,
  detail levels with infinite range: at most 209 pixels over 3/255. G-buffer views (normals, unlit) with straddlers:
  at most 40 pixels. Verify: 0 off by level everywhere.
- A field with a draw distance first differed in the lit image (34k px, max 52/255), only with GI on: the GI probe grid
  is fitted to the scene's objects, and the foliage clusters in range were among them. `EnsureGIProbeGrid` now adds the
  GPU jobs' boxes (and their count to the signature): the same 17x4x14 grid, 33 px left.
- Real scene (Präsi x20, pinned view, `HE_CAPTURE_FRAME`): 787590 plants from the GPU + 9676 from 7 layers still on
  clusters = the CPU path's 797266 exactly; image 319 of 2.4M px over 3/255 (control 0).
- Shadow cull: verify counts per cascade equal (Masked field, GI off: 210 px, single pixels on the checker cut).
  Wireframe, secondary viewport, `RenderSceneImage` (turned still, GI off: 9 px): equal.
- `foliageGpuWanted` is decided before the frame's walk (`FoliageGpuPossible`), so a render-path switch never leaves a
  frame whose walk dropped the clusters without the GPU drawing them. Stores a walk no longer reports leave
  `foliageGpuEligible` (a re-scattered layer's old address can come back).
- Perf (Präsi x20, 1M plants, pinned view, warmup 300, 100 frames, replay off): `ExtractFoliage` 8.08 → 0.078 ms
  (`FoliageGpuJobs` 0.011, `Metal::FoliageCull` CPU 0.022), fps 8.4 → 9.4, GPU p50 98.7 → 97.5 ms (G-buffer 32.7 → 31.3,
  shadow 40.9 → 41.2, SSAO equal). The capture lists no compute encoders (step 7's cull is not listed either); the
  passes sum to the frame time (`detailedSumOverGpu` 1.0), so the kernels are inside the frame total above.

### Not done yet

- 8c: hysteresis. The GPU takes plain levels, the CPU path holds a level within `lodHysteresis` of a boundary
  (memory per plant). Wanted: a stateless band plus a dither fade in the shader, checked with a camera flight.
- 8d Vulkan/MoltenVK, 8e landscape indirect. GL 4.1 keeps the CPU clusters (no compute). D3D11/12, GL 4.5: not built
  here, listed in Hive step 20 / PR #261.

## Handoff

Next steps, in order: 8c (`foliageCullKernel` level choice + fade, CPU twin in `EncodeFoliageCull` verify and in the
parity test), 8d (port `PrepareFoliageGpu`/`EncodeFoliageCull`/kernel to `VulkanRenderer`, SPIR-V foliage twins exist
since 8804b40d2), 8e. Scripts: `$S/ab10.sh Metal "<configs>"` for the A/B, `pin_run.sh` for perf.
