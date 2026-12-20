# GPU-driven step 20: the PC catch-up (2026-12-13)

Topic 384, step 20. NN-WS03 (Windows 11, RTX 4070 + Radeon iGPU), branch `claude/project-thread-m36wtj`. Scope: the step-15
shadow cache on the real Windows drivers (Vulkan with the validation layer, then D3D12, D3D11, GL 4.3+). Steps 16+ and
the other gaps (section "Not done") stay open.

## What landed

| Backend | Shadow cache | How |
|---|---|---|
| Vulkan (NVIDIA) | already there (Mac bee) | validated, see below; `keptMove` / `forEachView` instead of its own copy of the arithmetic |
| D3D12 | **new**, default on | `D3D12Renderer.cpp` shadow pass: static array + scratch layer (`CreateCommittedResource`, 3 + 1 layers, DSV per static layer), rect clear with `ClearDepthStencilView(rects)`, `CopyTextureRegion` with a box for the moves and the static-to-final copies, three barrier phases per frame (A static draws, B copies, C final draws) |
| D3D11 | **new**, default on, **whole layers only** | static array only; `ShadowPageCache::finish(false)` turns a cascade that would need a rect or a move into a whole one, a cascade with nothing to do is kept |
| GL 4.3+ (NVIDIA 4.6) | already there (GL 4.1 scheme) | `CopyShadowRect` uses `glCopyImageSubData`; GL 4.1 / macOS keeps the depth blits |

Shared (`HorizonRendering/ShadowCache.h`): `keptMove(c, yUp, Move&)` (the whole-texel move of the kept maps, through the
scratch layer) and `forEachView(c, yUp, f)` (the cascade's draws for the frame, pass 1 before pass 2, in the rows of the
backend) replace the arithmetic that Vulkan and GL each had; D3D12 uses them too. `finish(bool partialCopies)` is the D3D11
mode. Metal keeps its own copy of that arithmetic (not buildable here).

Also: `GetFrameGpuStats` of D3D12 and D3D11 now fills the VRAM of the process and the OS budget (DXGI
`QueryVideoMemoryInfo`; Vulkan and Metal did, D3D and GL showed 0 / 0). GL: still 0 / 0.

Windows build breaks found on the way (both from step 16, fixed): `ClusterArena.h` declared `kMissSelf = 1u, kMissRefined = 2u`
in one statement, MSVC C2487 on the second name in the exported class (no TU that includes the header compiled);
`test_cluster_build.cpp` used POSIX `setenv` / `unsetenv`. The d2cdea474 fix of a `makeImage` call that a comment had
swallowed was already upstream (7d9367c66) and dropped in the rebase.

## Verified (NN-WS03, Release, hidden window, vsync off, `HE_GPU_DEBUG` = validation / debug layer on)

Scenes of the `Test` project (F:\hw384x): a = 1024 objects, b = 3000, d = 100000. Cases: `still`; `fly` (`HE_PERF_CAM_FLY=0.08`)
and `spin` (`HE_PERF_CAM_SPIN=0.004`) both stopped at frame 200 (D3D12/D3D11/Vulkan) or 520 (GL: the scene arrives late in
frames) and photographed at frame 450 / 1500. Every cell is a picture A/B between runs: two reps with the cache off, two with
it on; "px>8 / px>32 / max" = pixels whose max channel differs by more than 8 / 32 of 255, and the largest difference. The
off/off and on/on columns are the controls (same switch, two runs); the four off/on columns are the A/B.

**Vulkan** (RTX 4070, validation layer): 0 validation errors in 71 runs (logs in `raw/`). Exactly 2 WARN lines per run, always the same:
"Vertex attribute at location 1 / 2 not consumed by vertex shader" (the shadow and depth pipelines reuse the scene vertex
input; left as it is). Also clean: `HE_GPU_CULL=1` on all scenes. **Correction (run 2):** this paragraph first said the cluster
LOD and foliage witnesses (`dump.py`, `HE_DUMP_CLUSTERTEST=6` / `HE_DUMP_FOLIAGETEST=20000`) were "equal to the pixel". They were,
but `dump.py` renders one frame in a short run and never engages the GPU-driven path (identical pictures even for
`HE_DUMP_VIEWMODE=clusters`), so that equality proved nothing. The real witnesses are in "Run 2" below (`clu.py`).

| scene | case | gpu cull | off/off | on/on | off/on (4 pairs) |
|---|---|---|---|---|---|
| a | still | - / gc1 | 0/0/3, 0/0/3 | 0/0/1, 0/0/1 | 0/0/3 .. 0/0/0 |
| a | fly | - / gc1 | 0/0/5, 0/0/0 | 0/0/1 | **1**/0/9 (one pixel, both) |
| a | spin | - / gc1 | 0/0/1 | 0/0/0, 0/0/1 | 0/0/4, 0/0/1 |
| b | still, fly, spin | - / gc1 | 0 | 0 .. 2 | 0 .. 2 |
| d | still, fly, spin | gc1 | 0/0/1, 0/0/0, 0/0/0 | 0/0/0, 0/0/5, 0/0/0 | 0/0/0 .. 0/0/5 |

After the rebase onto step 16 and the move to `keptMove` / `forEachView`, the same Vulkan scene a fly picture with the cache
on is within 5 of 255 of the earlier one (0 px over 8), not bit-identical: step 16 and stage A2 came in between.

**D3D12** (debug layer): no error. WARN counts per scene (39 / 10 / 9: `ClearRenderTargetView` clear values and a pixel shader
that expects a bound RT) are the same with the cache on and off. The box `CopyTextureRegion` on depth is accepted by the
debug layer and gives the right pictures. All 9 cells: 0 px over 8; scene a fly: max 8 (off/off control 1); the other cells 0.

**D3D11**: still, spin: 0/0/0 in all scenes. fly: 0/0/0 in all scenes with whole layers (final design). The first version
(rects: box `CopySubresourceRegion` on the depth maps, a rect reset from a cleared layer) gave 1885 .. 3467 px over 8
(max 77 .. 103) in fly of every scene, the same numbers in all four pairs while the controls were 0, and nothing in still
and spin (they copy whole layers only). Which part was wrong was not isolated: the engine has no D3D11 debug layer.

**GL** (NVIDIA 4.6, `glCopyImageSubData`): scenes a and b, all cases: 0/0/0 everywhere, controls too. The fly run draws
shifted cascades (0,+-1 and 1,1 texels in the log), so the copies were used; scene d not run on GL (a run of scene a already
takes 70 s there at 1500 frames).

**Tests**: `he_tests --source-file=*test_shadow_cache.cpp`: 8 cases, 98 assertions pass (new: the backend's copies and draws
in both row orders; the whole-layer mode of `finish(false)`).

## Measured: the cache cost 20 ms of CPU a frame at 100k casters, now 2.9 ms

Scene d (100k objects, 25k visible, RTX 4070, 2000x1125, vsync off, debug layer / validation **off**), paired reps: cache off
then on, three times, interleaved, 300 frames each after 400 warm-up (`perf.py run`, `perf.py table`; p50s).

**Found by the first reps.** With the cache on, D3D12 scene d ran at 34 fps instead of 115: CPU p50 29 ms instead of 8.5, and
every GPU pass 4x slower (the GPU idled behind the CPU and clocked down; GPU p50 12.2 ms against 3.2, the `Shadow` pass
itself 0.000 ms). The cause is the CPU scope `D3D12::ShadowCache` (20.5 ms a frame; D3D11 23.1 ms): `ShadowPageCache::trackObjects`,
shared by every backend, hashed every caster byte by byte (FNV-1a over ~200 bytes with a runtime-sized copy per field) into a
`std::unordered_map` that was rebuilt every frame (a node per object). Before: `perf_before_hash_fix.md`.

**Fix** (`ShadowCache.cpp`, `ShadowCache.h`; no change in what is marked): the hash goes a word at a time with a compile-time
word count (`mixv`; each step is a bijection of the hash, so one changed word always changes it); the two maps become flat
vectors in list order that keep their storage; a frame whose caster list has the same keys in the same order (the common
case, the extractor's order is stable) is compared pairwise, a list that changed shape is compared by key (both sorted, the
hash part of the order, so a changed entry is one gone and one new, both marked). New test: "a caster list that changed shape
marks only what came or went". Steps measured on D3D12 scene d still: hash only (byte-wise, runtime size -> word-wise) 24.2 ms
(no gain: `raw/*hashonly*`), plus flat vectors 9.6 ms, plus the compile-time word count **2.9 ms** (the 18 cache-on runs
below: 2.86 .. 2.93).

After the fix (`perf_after_fix_d3d.md`; CPU p50 and GPU p50 in ms, off / on, three reps each):

| D3D12 d | GPU p50 off / on | CPU p50 off / on | Shadow pass off / on |
|---|---|---|---|
| still | 3.22/2.54, 3.23/2.84, 3.25/2.33 (median delta -0.68) | 8.7/11.3, 8.6/11.2, 8.5/11.3 | 0.96 / 0.000 |
| fly | 3.34/3.92, 3.23/3.89, 3.33/3.86 (+0.58) | 8.4/11.5 .. 8.5/11.5 | 0.96 / 0.71 |
| spin | 3.26/3.94, 3.23/3.91, 3.22/3.90 (+0.67) | 8.4/12.0 .. 8.6/11.9 | 0.96 / 1.24 |

| D3D11 d (whole layers) | GPU p50 off / on | CPU p50 off / on | Shadow pass off / on |
|---|---|---|---|
| still | 3.20/3.68, 3.39/3.78, 3.20/2.36 (+0.40, noisy) | 8.5/11.3, 10.5/11.8, 8.4/11.1 | 0.92 / 0.000 |
| fly | 3.38/3.68, 3.23/3.62, 3.27/3.13 (+0.30) | 8.3/11.3 .. 8.4/11.1 | 0.92 / 0.42 |
| spin | 3.20/3.80, 3.20/3.71, 3.23/3.78 (+0.55) | 8.5/12.2 .. 8.3/12.3 | 0.91 / 1.19 |

**What that says.** Scene d on this GPU is CPU-bound (8.5 ms CPU, 3.2 ms GPU) and its shadow pass is only ~0.96 ms, so
the cache has nothing to win there: still saves the pass (0.96 ms GPU), flying and spinning cost about as much as drawing
everything (the redraw is a scissored or a whole-layer pass of everything that moved, plus the static-to-final copies), and the
tracking costs +2.9 ms CPU a frame for 100k casters. **On scene d the cache is a small net loss on D3D12 and D3D11 (frame time = the
CPU time, 8.5 -> 11.3 .. 12 ms).** The gain the step-15 doc measured (Präsi, 39 ms of shadow GPU time per frame on Metal) needs a
scene whose shadow pass is expensive; none of the Windows test scenes has one (the Präsi palette is not on this machine).
Open question for the queen: a switch that turns the cache off for a scene whose shadow pass is cheap (cost model: tracking
~29 ns per caster against the last measured `Shadow` GPU time), see Handoff.

| Vulkan d (400 -> 1500 warm-up, fixed build only: no before run) | GPU p50 off / on | CPU p50 off / on | Shadow pass off / on |
|---|---|---|---|
| still | 3.33/2.49, 3.34/2.53, 3.34/2.52 (-0.82) | 9.2/11.9, 9.2/11.7, 9.2/11.8 | 0.94 / 0.002 |
| fly | 3.36/3.84, 3.36/3.83, 3.37/3.82 (+0.47) | 9.2/12.1 .. 9.1/12.1 | 0.94 / 0.62 |
| spin | 3.32/4.04, 3.33/4.02, 3.34/4.00 (+0.70) | 9.1/12.8 .. 8.9/12.5 | 0.94 / 1.30 |

Vulkan's `Vk::ShadowCache` scope: 3.08 .. 3.11 ms a frame, the same as D3D (it is the same code). The Vulkan reps are the
tightest of the three (+-0.02 ms between reps here, the +-1.5 ms drift of earlier runs did not show; paired anyway).

**GL 4.6 (NVIDIA), scene a (1024 objects), GL's shadow pass is the expensive one** (GL timer queries work in this capture, warm-up 1500
frames; no before run for the tracking, its cost here is 0.033 ms for 1024 casters):

| OpenGL a | GPU p50 off / on | CPU p50 off / on | Shadow pass off / on |
|---|---|---|---|
| still | 11.68/3.36, 11.43/3.29, 11.45/3.29 (**-8.16**) | 13.1/4.9, 12.7/4.6, 12.8/4.6 | 7.5 .. 8.2 / 0.002 |
| fly | 11.44/4.37, 11.37/3.97, 11.37/4.03 (**-7.34**) | 13.0/6.5, 12.9/5.4, 12.8/5.5 | 7.5 .. 7.7 / 0.83 .. 1.09 |
| spin | 11.80/11.86, 11.59/11.77, 11.54/11.76 (+0.18) | 13.3/13.4, 12.9/13.1, 12.9/13.1 | 7.4 .. 7.9 / 7.6 .. 7.8 |

So the cache pays where the shadow pass is heavy (GL: 7.5 ms of 11.5): a still frame costs 3.3 ms instead of 11.5, flying 4.0 .. 4.4.
`spin` (the camera turns on the spot) changes the cascade fit's basis every frame, so every cascade is drawn whole, as with
the cache off: no gain, +0.1 ms for the bookkeeping. D3D12, D3D11 and Vulkan show the same on scene d (their shadow pass is
~0.95 ms; spin costs +0.3 ms there).

**VRAM stats** (new on D3D12 / D3D11 / GL): `countersMedian` of the capture reads vramUsedMB / vramBudgetMB 406 / 11242 (D3D12 d),
440 / 11242 (D3D11 d), 549 / 11242 (Vulkan d, was there), 2271 / 12282 (GL a: `GL_NVX_gpu_memory_info`, the whole GPU's use, not
the process's, and the card's VRAM instead of an OS budget). Only NVIDIA exposes it on GL; elsewhere GL stays 0 / 0.

## Run 2 (2026-12-18): the tip on Vulkan, floating-origin on D3D, the visibility buffer under validation

**Vulkan at the tip, GPU-driven on by default** (`GpuCullWanted()` is true on Vulkan now): 48 sweep runs (scenes a/b/d x still/fly/spin
x cache off/on, `HE_GPU_CULL` default and 0), 0 validation errors, the two WARNs above only; cache off vs on pixel-equal
(0/0/0 in every cell but one: scene a spin had one *empty* off run, the scene had not loaded yet, a harness race that did not
come back on the re-run); gpu-driven vs `HE_GPU_CULL=0`: scene a 0/0/0, b 0/0/5, d 1/0/15 (px>8 / px>32 / max).

**Cluster / skinned / foliage witnesses, the right way (`clu.py`).** `dump.py` renders one frame in a short run and does not
engage the GPU-driven path, so run 1's "equal to the pixel" for them was empty. `clu.py` keeps the editor running (`HE_DUMP_PATH`
+ `HE_DUMP_QUIT=0` + `HE_CAPTURE_FRAME=450`); the hook's `img/<label>.dump.bmp` is taken at a fixed frame and is
deterministic, the later `img/<label>.ppm` is the perf capture's own flying camera (the two ppm pictures of one switch set differ
by 46 % of the pixels, so never compare those; it is also why the "triangles selected" lines after the hook change from run to
run, 714 .. 6591). `dump.bmp` A/B, px>2 / >8 / >32 / max:

| pair | result |
|---|---|
| cluster LOD run vs run, vs shadow cache off, vs `HE_CLUSTER_STREAM=0` | 0/0/0/0 (controls and A/B) |
| `HE_GPU_CULL=1 HE_CLUSTER_LOD=0` vs `HE_GPU_CULL=0` | 0/0/0/1: the GPU cull alone is the CPU path |
| cluster LOD vs LOD off | 1167/134/37/137 of 921600 px: the cut replaces the mesh (silhouettes at distance) |
| `HE_VISBUFFER=1` vs not; vis run vs run | 1/1/0/10; 0/0/0/0 |
| skinned clusters run vs run; vs `HE_GPU_CULL=0` | 0/0/0/0; 842/36/20/95 (the cut again) |
| foliage `HE_DUMP_FOLIAGETEST=20000`: all variants | 0 .. 1 px, **but the picture holds no foliage**: nothing proven |

Validation in all of these (also `HE_CLUSTER_STREAM=0`, `HE_DUMP_VIEWMODE=clusters`, foliage with `HE_FOLIAGE_DAG=1`): 0 errors.

**The visibility buffer (`HE_VISBUFFER=1`, step 13) was not clean on NVIDIA: 47 errors per run, three causes, fixed in
`VulkanRenderer.cpp`:** (1) `m_vis.rp` / `gbLoadRP` carried `VK_ACCESS_SHADER_READ_BIT` in the first dependency's
`srcAccessMask` that `m_gbufferRP` lacks; the layers compare dependencies for render-pass compatibility, and the G-buffer
pipelines run inside `gbLoadRP` (:13219); (2) the ID image (RG32Uint) was bound with the linear `m_albedoSampler`, and a format
without `FILTER_LINEAR` must not be sampled with one: it uses the point sampler `m_gbSampler` now (:17895; the shaders `texelFetch`);
(3) `gl_PrimitiveID` in `vis_id.frag` is SPIR-V `Capability Geometry`: `geometryShader` is enabled where the device has it
(:2648; no geometry stage is used, MoltenVK lacks the feature and is unchanged). After the fix: 2 WARN, 0 errors, pictures
unchanged (above). Not exercised: a graph material's resolve (`visibilitySource`), skinned meshes (the vis resolves static
slots only; the skinned run logs no "visibility buffer on").

**D3D12 / D3D11 floating origin** (`1eabac133`; the Mac and Vulkan renderers had it, the two D3D ones did not). A shift
(`HE_GAME_SHIFT_AT=<frame>` in the exported game) jumped the sky, the shadow cache and the TAA / motion blur / SSR / GI / fog history.
Fix: `HE::ReprojectionOrigin::rebase(...)` after the walk (`m_reprojOrigin`), `SkyFrameInputs::worldOrigin`, `ShadowPageCache::begin(..., origin)`
and `cameraMoved` that does not count the shift. Witness (`shift.py`, `shift_all.py`, `shift_table.md`; capture 151 / 160, case
"post" = TAA + motion blur + SSR): picture shift vs no shift, px>2 / >8 / >32 / max, OLD runtime vs NEW:
D3D12 139811/43202/15293/136 -> 95/33/0/16 (frame 151), 30322/3814/602/57 -> 377/100/0/28 (160); D3D11 139560/43189/15289/136 -> 83/36/0/16,
28288/3821/601/57 -> 286/108/0/28; without post effects (case "base") old = new (the control no-shift pair is 15..47 px >2). Vulkan new
is 69/24/0/19 and 276/101/2/42. The remaining ~100 px >8 are the new frame's own TAA convergence. `he_tests`: 6957 cases pass, 0 fail
(run at `1eabac133`, before the Vulkan fixes above).

## Run 3 (2026-12-20): the Vulkan foliage path was empty on NVIDIA, two bugs

The step's last unproven item (Vulkan foliage clusters under validation) turned out to hide a functional bug. Run 1 and 2 said
"0 validation errors, equal to the pixel" for `HE_DUMP_FOLIAGETEST` and run 2 added "but the picture holds no foliage". Why it was
empty, in order of discovery:

1. **The Test scenes hold a Terrain.** The witness ground is converted to a tile landscape, which takes the scene's only Terrain
   ("The scene has more than one Terrain: one tile world can take one", then "0 tile(s) resident"): no field, no foliage. `clu.py`
   now takes `HE_AB_SCENE=none` (no project, an empty editor world), the field streams in (16 tiles, 20000 instances).
2. **A layer without a material is never GPU-eligible** (`foliageLayerReady`: `mat == UUID{}`), the default cube witness draws on
   the CPU clusters. `HE_DUMP_FOLIAGEMAT=graph` (flat magenta) makes the layer eligible: "foliage on the GPU (16 layers, 256
   buckets in range ...)". A built-in sphere does not work here either (not resident without engine content).
3. **With the GPU path engaged the picture still held ground only** (2 colours; CPU path 4206), while `HE_GPU_CULL_VERIFY=1` said
   GPU 5467 = CPU 5467 plants and 38 indirect draws were recorded. Cause: the plant's pose is a 16-byte `uvec4` in the shaders
   (`foliage_pose.glsl`), but the three vertex-input states of the foliage twins declared it `VK_FORMAT_R32G32_UINT` (8 bytes):
   z = 0, w = 1 reached the shader, `unpackHalf2x16(1).y` = scale 0, every plant collapsed to a point. No validation message for it
   (a shader may read more components than the format has). `VulkanRenderer.cpp:151` (`FoliageDepthInput`: shadow, velocity, GI, SSAO
   twins), `:5191` (the material twin: G-buffer), `:24408` (SSR twin) are `VK_FORMAT_R32G32B32A32_UINT` now. MoltenVK drew
   correctly with the narrow format (the Mac handoff's images), so this is NVIDIA-only as found; the wider format reads exactly the
   pose and is valid there too, but the Mac was not rebuilt.
4. **A real validation error on the foliage cluster path** (only visible once a layer's mesh has a DAG): the barrier after
   `foliage_cluster.comp` reused the first barrier's `dstAccessMask` (`SHADER_READ | SHADER_WRITE` for the next cull) with only
   `DRAW_INDIRECT | VERTEX_INPUT` as destination stages: 10 `vkCmdPipelineBarrier` errors per run (the layer stops reporting after
   10). It sets `INDIRECT_COMMAND_READ | VERTEX_ATTRIBUTE_READ` now (`:14363`).

**New witness mode** `HE_DUMP_FOLIAGEMESH=dag` (`DumpGroundWitnesses.cpp`): the built-in cube with a cluster DAG (1 cluster, 24
vertices: the only DAG mesh a machine without a mesh project has). The log line "foliage on the GPU" now also carries the cluster
slot count (16 with a DAG layer, 0 with `HE_FOLIAGE_DAG=0`), so the run proves which path it took.

Pictures (hook `dump.bmp`, Vulkan, `HE_GPU_CULL=1`, camera 0,40,-120, pitch -20; `ppmdiff.py`, px>2 / >8 / >32 / max of 921600 px):

| pair | result |
|---|---|
| GPU foliage run vs run (control) / CPU path run vs run (control) | 0/0/0/0, 0/0/0/0 |
| GPU foliage vs CPU cluster path (`HE_FOLIAGE_GPU=0`) | 10/2/0/17 (two px at 1206,379-380) |
| DAG layer run vs run (control) | 0/0/0/0 |
| DAG layer vs `HE_FOLIAGE_DAG=0` / vs the plain cube layer | 1/1/1/100: one px at 498,370, a far-horizon cube a few px big; the DAG's quantised cube corners are the suspect, not isolated |
| DAG layer, shadow cache on vs `HE_SHADOW_CACHE=0` | 0/0/0/0 |
| before the fix: GPU foliage vs CPU path | the picture holds 2 colours (ground and sky), CPU 4206: all plants gone |

Validation: all 8 foliage runs and 3 regression runs: 2 WARN (the known vertex-attribute-not-consumed pair), 0 errors; the DAG
runs had 10 barrier errors before change 4. Regression of the earlier witnesses on the changed build: cluster LOD (scene b, 6
spheres) vs run 2's `u_clod_1.dump.bmp` 0/0/0/0, vs cache off 0/0/0/0, `HE_VISBUFFER=1` 1/1/0/10 (the same as run 2).
Not measured: GPU time of the foliage path on this machine (the witness is a correctness witness, 20000 plants).

## Where each item of the step stands (2026-12-20)

| Item | State |
|---|---|
| (a) VRAM used / budget on Vulkan, D3D12, D3D11, GL | done: run 1 (D3D12/D3D11/GL), Vulkan had it; read in step 21's table |
| (a) the capture waits for the load | done: `he_perf_capture.py --expect-total` (99bb4a749), used by step 21 |
| (a) "3 alternating pairs < 5 %" | replaced by Connor's rule (3+ interleaved reps, paired deltas), met in step 21 |
| (a) presentation palette (Präsi) | **owned by no step**: the project is not on this machine; named in the handoff |
| (a) Vulkan on the Radeon iGPU (`VK_ERROR_FRAGMENTATION`) | step 22's smoke ran on the AMD iGPU; the open part is step 28 |
| (b) `GpuSceneMirror` upload D3D12 | done in step 22 (pool + tables, dirty ranges); the draw path is steps 23-25 |
| (b) `GpuSceneMirror` upload D3D11 / GL 4.3+ | open: steps 26 / 27 |
| (b) scene d on the PC | done: step 21 (4 backends x 3 reps), step 22 (D3D12) |
| (c) Windows CI after 720e867b6 | green on `fa305cdfa` (run 50312592328, jobs Windows / macOS / Linux / Linux Vulkan); this run's code is a new push |
| shadow cache on D3D12 / D3D11 / GL 4.5 / Vulkan | done: runs 1 and 2 (this document, "What landed") |
| anchored cascade depth range (`RenderExtractor.cpp`) on D3D / GL | no change needed: the same GL-clip matrices, `kD3DClipFix` is linear; the A/B pictures of run 1 are the proof |

## Not done / not verified

- Mac / MoltenVK after run 3's two Vulkan changes (not buildable here): the pose format is wider, the barrier narrower; CI's
  Linux lavapipe job runs the Vulkan path.
- A foliage layer whose mesh has many clusters and several DAG levels on Windows: the `dag` witness is a 1-cluster cube (the cut
  can only pick that cluster), so the cluster *selection* of foliage is not proven here, only the path (pipelines, barriers,
  indirect draws, own-vertex arena). A real mesh project on the PC (or a bigger generated DAG mesh) would do it.
- The 1 px difference of DAG vs no DAG (above), and the shadows of the GPU foliage as pictures (the hook's camera shows ground
  shadow in the colour count, nothing was compared per pixel beyond the cache on/off).
- D3D11 with rects, the cheap-shadow switch, the two Vulkan WARNs, `test_cluster_build`'s Windows flake (line 378, step 16's):
  step 28. D3D12 / D3D11 / GL ports of the GPU-driven path: steps 23-27.

## Files of the measurements

`docs/perf-audit/raw-gpu-driven-step20/`: `ab.py` (one editor run through `scripts/he_perf_capture.py`; `--perf` = no validation
layer, `--cap` / `--stop` / `--warmup` / `--tag` / `--env`), `sweep.py` + `abtable.py` + `ppmdiff.py` (picture A/B),
`perf.py run|table` (paired reps), `dump.py` (the `HE_DUMP_*` witnesses, one frame, does NOT engage the GPU-driven path), `clu.py`
(run 2: the same hooks inside a long editor run, `img/<label>.dump.bmp` is the picture to compare; run 3: `HE_AB_SCENE=none` runs
with an empty world, `HE_AB_COUNTERS=1` keeps the draw / triangle counters; the foliage labels are `fa_*`, `fdag*`, `pose_*`, `reg_*`), `shift.py` + `shift_all.py` +
`shift_table.md` (floating-origin witness on the exported game), `perf_before_hash_fix.md`, `perf_after_fix_*.md`,
`ab_after_tracking.md`, `results.csv`, `dump_results.csv`, `raw/*perf*.summary.json`, `raw/u_*.summary.json` (the perf and run-2 runs). Not committed: `*.log` (git-ignored:
the sweep / chain logs and `raw/*.log`, the validation and debug-layer counts come from them; attached to topic 384 as
`step20_logs.zip`), the pictures (`img/`, 380 MB of PPM) and `raw/*.profile.json` (1.1 GB).

## Handoff

- **Topic / step:** 384, step 20 (PC catch-up), run 3 closes it: every item is done here, done in another step, or owned by an open step (table "Where each item of the step stands"); the residuals are steps 23-28
- **Branch / commit:** `claude/project-thread-m36wtj`; run 3: the commit after `fa305cdfa` (pose format, cluster barrier, `dag` witness, this doc); run 2: `1eabac133` D3D floating origin, then the Vulkan visibility-buffer fix; run 1: 65866b1ff, d4d484675 (cache on D3D12/D3D11/GL 4.3+), f7405211e (step-16 MSVC fixes)
- **Done (run 3):** the Vulkan GPU foliage path draws on NVIDIA (pose vertex format `R32G32_UINT` -> `R32G32B32A32_UINT` in 3 places: it drew nothing, the cull verify and validation were green), the foliage cluster barrier has no validation error any more (10 per run -> 0), a foliage witness that engages the path (`clu.py` `HE_AB_SCENE=none`, `HE_DUMP_FOLIAGEMAT=graph`, `HE_DUMP_FOLIAGEMESH=dag`, log line with the cluster slot count); GPU foliage = CPU cluster path to 10 px >2 (max 17), DAG on/off 1 px, cache on/off 0 px, controls 0; earlier witnesses (cluster LOD, vis buffer) unchanged on the new build.
- **Done (run 2):** D3D12 / D3D11 floating-origin shift (sky, shadow cache, TAA/MB/SSR/GI/fog history: 139.8k -> ~90 px >2 in the witness); Vulkan at the tip with GPU-driven on by default, 48 runs 0 validation errors; cluster LOD / stream / skinned / GPU cull pictures equal where they must be (`clu.py`, table in "Run 2"); `HE_VISBUFFER=1` 47 -> 0 validation errors (3 fixes), picture unchanged; run 1's cluster/foliage "equal" claim corrected (the witness was empty).
- **Done (run 1):** step-15 shadow cache runs on every Windows backend (Vulkan validated with the layer on, D3D12 new, D3D11 new in whole-layer mode, GL 4.3+ with `glCopyImageSubData`), pictures equal to the cache-off path; the cache's CPU tracking (20 ms at 100k casters, shared by all backends) cut to 2.9 ms; VRAM stats on D3D12/D3D11/GL.
- **Files touched:** `HorizonRendering/ShadowCache.{h,cpp}` (`keptMove`, `forEachView`, `finish(bool)`, `trackObjects` + `mixv`:132); `D3D12Renderer.cpp` (`shadowTransition`:1619, `copyShadowRect`:1633, `createShadowArray`:1722, shadow pass ~14850); `D3D11Renderer.cpp` (`createShadowArray`:1686, shadow pass ~8930); `OpenGLRenderer.cpp` (`CopyShadowRect`:13004, cache block ~13030, VRAM ~16946); `VulkanRenderer.cpp` (uses `keptMove`/`forEachView`; run 2: `geometryShader` :2648, vis pass dependency :13219, vis ID sampler :17895); `D3D12Renderer.cpp` / `D3D11Renderer.cpp` (run 2: `m_reprojOrigin.rebase` after `m_extractor.extract`, `skyIn.worldOrigin`, `shadowCache.begin(..., origin)`); `ClusterArena.h`, `test_cluster_build.cpp` (MSVC); `tests/test_shadow_cache.cpp`.
- **Verified:** he_tests `*test_shadow_cache.cpp` 10 cases / 106 assertions pass (after the tracking rewrite); Vulkan 71 runs 0 validation errors (2 benign WARN each); D3D12 debug layer no error; picture A/B (off/off, on/on controls + 4 off/on pairs per cell) scenes a/b/d x still/fly/spin: Vulkan, D3D12, D3D11 <= 1 px over 8/255 (D3D12 scene a fly max 8), GL scenes a, b exact; after the tracking rewrite scene b only (`ab_after_tracking.md`): D3D12 and Vulkan fly + spin, GL fly, every cell 0/0/0 incl. controls, 0 validation errors; paired perf reps (3 each, interleaved) in the "Measured" section.
- **Verified (run 2):** floating-origin witness on the exported D3D12 / D3D11 / Vulkan game, old vs new runtime (`shift_table.md`); `he_tests` 6957 cases pass, 0 fail (at `1eabac133`); vis runs 2 x `HE_VISBUFFER=1` + control, 2 WARN, 0 errors, `dump.bmp` 1 px >2 (max 10) off the non-vis picture.
- **Verified (run 3):** `he_tests` at the run-3 tree (scratch APPDATA): 6958 cases, 6956 pass, 2 fail, both `test_inspector_ui.cpp` clipboard cases (`clipboardComponentKey()`, lines 424 / 512: the known headless-clipboard noise of this machine, nothing near the renderer); the Windows job of CI was green on `fa305cdfa` (the code before run 3). Editor rebuilt (`HorizonEditor`) from the run-3 tree and run: 8 foliage + 3 regression runs, 2 WARN, 0 validation errors.
- **Not verified:** CI of the run-3 commit (dispatched after the push, not waited for, link in the Hive post); Mac / MoltenVK with the wider pose format and the narrower barrier mask (not buildable here); foliage cluster *selection* on a many-cluster DAG (the witness mesh has 1 cluster); GPU time of the foliage path on the PC; a graph material's vis resolve; Metal keeps its own copy of the cache arithmetic; GL scene d and GL 4.1 / macOS (untouched); D3D12 / GL on the Radeon iGPU; the cache win on D3D12 / D3D11 / Vulkan (no PC scene has an expensive shadow pass; Präsi palette missing).
- **Decisions taken:** D3D11 draws a cascade whole or keeps it (`finish(false)`): its box-copy path gave wrong pictures in fly and the cause was not isolated (no engine D3D11 debug layer); `trackObjects` rewritten in shared code because the PC reps showed a 4x frame-time loss (CPU 8.5 -> 29 ms on scene d), not a Windows-only bug, semantics unchanged (marks the same boxes, new test); VRAM on GL = whole GPU via `GL_NVX_gpu_memory_info` (NVIDIA only); the vis ID image is sampled with the point sampler and `geometryShader` is requested whenever the device has it (the layer demands it for `gl_PrimitiveID`); D3D floating origin reuses `HE::ReprojectionOrigin` instead of per-backend maths.
- **Decisions suggested, not taken:** on a cheap-shadow scene the cache is a small net loss (scene d D3D12: frame 8.5 -> 11.3 ms CPU, GPU -0.7 .. +0.7): a runtime switch from the last `Shadow` GPU time against ~29 ns x casters of tracking; or dirty flags from the ECS instead of hashing every caster. Fix the two Vulkan WARNs (vertex attributes 1 and 2 not consumed by the depth pipelines) separately.
- **Pending, with the owner:** GpuSceneMirror upload + pool on D3D11 / GL 4.3+ and the whole GPU-driven path on D3D12 / D3D11 / GL: steps 23-27 (D3D12's upload is done, step 22); cheap-shadow cache switch, D3D11 rect copies, the two Vulkan WARNs, Radeon-iGPU Vulkan, `test_cluster_build.cpp:378` on Windows: step 28; scene d on the final build: step 29. **Owned by no step:** the Präsi palette on Windows (the project is not on NN-WS03), a foliage DAG witness with many clusters (a real mesh project or a bigger generated DAG mesh; fits steps 25 / 28), the Mac check of run 3's two Vulkan changes.
- **Traps:** a change to `ShadowCache.h` recompiles all five renderers (~4 min with `-j8`); perf captures must run without `HE_GPU_DEBUG` (any value, even 0, turns the layer on and distorts the timings), `ab.py --perf` does that; a fast backend loads the scene late in frames (`--warmup 1500`, `--stop 520` on GL); `ab.py`'s deploy is `F:\hw384t\deploy\Editor`, rebuilding overwrites it mid-run; never `Copy-Item` a saved .cpp back (keeps its mtime, ninja skips it). Run 2: the exported game on D3D12 / Vulkan hangs at exit (zombie `FgWitness.exe`, ignores kill) while Streamline / DLSS / FSR / XeSS DLLs sit next to it: export without them or use D3D11 (`shift.py` uses `exp_nosl` copies and a 60 s timeout); `dump.py` pictures prove nothing for the GPU-driven path, use `clu.py` and its `dump.bmp`; the `.ppm` of a long run follows the capture camera. Run 3: **a green cull verify and a silent validation layer do not mean the draw shows anything** (the pose-format bug passed both): look at the picture, count its colours; a witness scene whose result is empty proves nothing, check the log for the path's own line ("foliage on the GPU ... N cluster slots") before trusting a 0-px diff.
- **Next steps:** 1. Step 23 (D3D12 GPU cull + ExecuteIndirect) starts from step 22's handoff (add the table readback compare). 2. Whoever ports the foliage path (step 25) reads "Run 3" first: the foliage witness needs `HE_AB_SCENE=none`, a material on the layer and a mesh that is resident, a pose attribute is a 16-byte `uvec4` (R32G32B32A32_UINT in Vulkan; check the D3D / GL input layouts for the same 8-byte mistake). 3. Cheap-shadow switch (step 28). 4. Re-run `perf.py` after any change to `trackObjects` / `mixv` (the `D3D12::ShadowCache` scope must stay ~3 ms at 100k).
