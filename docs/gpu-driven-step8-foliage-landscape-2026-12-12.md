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

## 8c: the detail-level hysteresis on the GPU (Metal)

The CPU path keeps a plant on its level while it is within `lodHysteresis` (default 2 m) of the boundary, from per-plant
memory. The GPU path now does the same: one byte per plant next to the poses (`FoliageGpu::Store::levels`, 0xFF = none;
17 B per plant in all). A straddler job carries `had`: the level the whole bucket had, 0xFF, or 0xFD = the GPU's bytes
hold it (the extractor marks such buckets 0xFD, which the CPU path reads as "no level", so a layer that falls back to
clusters starts plain). `foliageCullKernel` applies `Levels::choose` and writes the byte; the shadow cull reads what
the camera cull wrote and chooses the same. Whole buckets need no bytes (the bucket memory holds their level). No fade:
the CPU path has none either, this is its exact behaviour.

- Camera flight (`flight` in `ab10.sh`: 150 frames, 1.5 m and 0.3 deg per frame, two detail levels, draw distance
  200, GI off): GPU vs CPU clusters 29 px. The test is sensitive: the CPU flight against a still at the same final pose
  differs by 5766 px (the held levels). Verify during the flight: no MISMATCH (it allows plants within a band, since
  the CPU recount has no memory).
- Test: a straddler's job reads the GPU's bytes after the first walk (`had == kFoliageGpuLevels`).

## 8d: the same on Vulkan (MoltenVK)

`VulkanRenderer::prepareFoliageGpu` / `encodeFoliageCull` / `shaders/foliage_cull.comp` port the Metal path one to one
(stores = pose + one level byte per plant, 17 B as on Metal, set 1 per store; jobs/layers/mask/args/list per site and frame slot, set 0;
one workgroup per job, append via `atomicAdd`). The plant's matrix comes from its 16 B pose in every pass: material
G-buffer and shadow cut-out twins (`GetOrBuildMaterialPipeline(..., foliage)`, attribute 4), built-in twins
`{scene_shadow,ssao_pos,gi_gbuf,taa_velocity}_foliage.vert` (`-DHE_FOLIAGE`, `foliage_pose.glsl`, attribute 3) and
`MaterialShaderLibrary::reflPrepassVertexFoliage` for the reflection pre-pass. Draws: `drawFoliageCamera` (site 0) in
G-buffer, SSAO/reflection pre-pass, GI pre-pass, velocity (only without the static velocity); the shadow pass culls
all views once (site 1) and draws per layer view. The GI probe grid takes the jobs' boxes, as on Metal.
`foliageGpuPossible` needs every twin of a pass that runs, otherwise the frame keeps the clusters.

- Verify (`HE_GPU_CULL_VERIFY=1`, `ab10.sh Vulkan`, all 20 configs): GPU = CPU recount for camera and every shadow
  view, no MISMATCH; flight 271 plants off by level within the hysteresis band (as on Metal).
- Image vs CPU clusters, below the cloud band (rows 300+, where two CPU runs differ by 0 px in every config): 7-35 px
  over 3/255 (graph 7, lods 23, dist 29, normals 35, flight 30), the Masked field 216 px in 48 specks of at most 9 px
  on the cut-out edges; the same as Metal's 35/210. Above, the clouds differ between any two runs (wind control 10739 px).
  Second viewport, `RenderSceneImage`, wireframe, normals/unlit, GI/SSAO/SSR/shadow off: same ranges.
- GI pre-pass: the AO contributors only, as Vulkan's batches there (Metal's pass draws everything, so it does too).
- Velocity: with the static velocity (default) the foliage needs no draw. Without it (`HE_TAA_STATICVEL=0`, `taaflight`:
  TAA on a moving camera) the foliage twin draws every plant static; skipping it gives 15480 px, drawing it 665 (455 on
  the ground, 27 over 16/255). The rest is edge coverage: the G-buffer computes `u.mvp * L` in another program than the
  velocity twin, so a silhouette pixel can fall on one side in one and not the other; the twin has a small depth bias
  (constant 2, slope 1) against the depth misses (1.7k px without it). The CPU clusters share one CPU-made mvp.
- Perf (Präsi x20, Vulkan, same pin/warmup/frames, replay off, one run per side): `ExtractFoliage` 7.08 → 0.089 ms
  (`FoliageGpuJobs` 0.014). fps (11.2/11.3), GPU p50 (88.6/88.2 ms) and the passes are within one run's noise; the frame
  stays GPU-bound.

## 8e: landscape patches in a few instanced draws (Metal, Vulkan)

Before: one draw per patch quadrant and skirt (180 patches = 203 draws in the check's ramp, 235 in the hills, per pass).
Now `HE::buildLandscapePatchDraws` (`LandscapeRenderFrame.h`) sorts the frame's patches into at most nine index ranges
(whole grid, four quadrants, four skirts) and writes one 48-byte `LandscapePatchInstance` per patch and range; each range
is one instanced draw. The patch choice stays on the CPU (the quadtree is ~200 patches, well under 0.1 ms); a GPU
patch cull would not cut a draw any more.

- Metal: instances in a 4 MB shared ring (`MetalLandscape.mm`), `[[instance_id]]` + buffer 21 in `kLandscapeMSL`; the
  material variant reads the same buffer (`kLandscapePatchInstances`, binding 58; `patch` is a GLSL keyword, hence `cell`).
- Vulkan: the push-constant block `LsPatch` is gone; uPatch/uPatchPos/uMorph are instance-rate attributes at binding 1,
  locations 1-3 (`VulkanLandscape::patchInstanceInput`, used by the fixed blend and the material pipeline). Ring as on Metal.
- GL 4.1 and D3D11/12 keep their per-patch draws (D3D still uses `vkls::PatchPush`).

### Verified (M5)

- `landscape_gpu_check`: draws 203/196/235 → 5/5/5. Metal exit 0, GL exit 0 (unchanged). Vulkan exits 1 as before on
  the same single line (first "relief level" run, 12001 px, deferred), every other number within run noise (the GI
  shadow count moves 4634-5469 between runs on both builds).
- Editor A/B (graph, taa, gi, distn; old vs new build, ground rows): Vulkan 0 px ≥3, Metal at most 2 px ≥3 (max 15/255).
  These scenes hold no tile landscape; the check above is the landscape witness.
- Editor tile world (`TILEWORLDGEN=8,300,20 CAMX=2000 CAMY=400 CAMZ=2000 PITCH=-25 TOD=12 DAYNIGHT=0 COVERAGE=0
  CLOUDHEIGHT=3000`; old vs new build, rows ≥150): Vulkan 19 px ≥3, Metal 25 px ≥3, none ≥16 (max 5/255). These ran
  without TAA (`HE_DUMP_AA` is a number, `AA=taa` reads as 0 = off). The ground's velocity draw (new instance input)
  is checked on the new build alone: `AA=3 GI=0 PANMOVE=3 PANYAW=0.3 FRAMES=60` against the same pan without AA, ground
  rows: 87 px (Metal) / 82 px (Vulkan) ≥16 of ~730k; a wrong velocity smears the whole panned ground. GPU time (`GPUTIME=600`, two runs each): Vulkan 28.67/28.68 → 28.69/28.71 ms, Metal
  19.42/19.43 → 19.33/19.34 ms (median), i.e. unchanged; the gain is the ~200 draw calls less per pass on the CPU.
- Found on the way, not from 8e (old build the same): on Metal with GI on, this hilly tile world shows dark speckles
  of a few pixels over ~40k px of the ground (gone with `GI=0`, not on Vulkan, which has no hardware RT here). Looks
  like ray-traced shadow acne against the height clipmap in the ray structure; recorded as a GI finding.
- he_tests landscape/material/reversed-z/foliage/instancing: 482 cases green, new case for the draw builder.

### Not done yet

- GL 4.1 keeps the CPU foliage clusters and per-patch landscape draws (no compute / no base instance in 4.1).
  D3D11/12, GL 4.5: not built here, listed in Hive step 20 / PR #261.

## Handoff

8a-8e done (Metal, Vulkan/MoltenVK). Next: step 9. Scripts:
`$S/ab10.sh Metal|Vulkan "<configs>"` for the A/B (compare the ground, the cloud band is noise), `pin_run.sh` for perf,
`landscape_gpu_check --only metal|vulkan|gl` for the ground (Vulkan's one remaining fail predates 8e).
