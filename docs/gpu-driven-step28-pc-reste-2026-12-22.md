# GPU-driven step 28: what was left on the PC (2026-12-22)

Started on NN-WS03 (Windows, RTX 4070 + Radeon iGPU), moved to a Mac when NN-WS03 went offline. The work NN-WS03 had not
pushed was rebuilt from the session transcript on top of `8fe561343`. Numbers below marked "PC" were measured on NN-WS03
with the same source before the move; the pictures marked "Mac" were taken on the rebuilt branch.

## Where the five acceptance points stand

| Point | State |
|---|---|
| Cheap-shadow scenes no longer lose with the cache on | still / fly: met (PC). Spin: CPU met (PC); GPU still lost 0.15-0.19 ms before the band fix, **not re-measured on the PC** |
| D3D11 rect copies, pictures equal in fly | **not met**: written, on `claude/project-thread-m36wtj-d3d11-rects`, pictures never seen |
| Vulkan 0 WARN | met with the two fixes (PC, 8 runs); **not re-checked** on the final binary |
| Vulkan starts on the Radeon iGPU | met (PC) |
| `test_cluster_build` passes on Windows | met (PC, Release; Debug not run) |

## Shadow cache

Two causes, both in `ShadowCache.cpp`, so every backend gets the fix.

* **Tracking cost.** `trackObjects` hashed all casters every frame (`ShadowCache` scope 2.0-3.2 ms at 100k casters), more
  than a cheap shadow pass costs to draw. Of the static mesh prefix it now looks only at the slots the extractor rebuilt
  (`RenderWorld::dirtyObjects`). It compares everything when a walk was missed, the origin shifted, the set of casters
  changed, or the last walk rebuilt all (the backends set `maskedShadow` after tracking).
* **Diagonal moves.** A move in x and y marked a column band and a row band. They overlapped, `markRect` merged them into
  their bounding rect, the whole map: a turning camera redrew everything most frames (416 of 533 moved frames drew 768
  of 768 pages). The row band now sits beside the column: 93 pages (31 per cascade), seen in the Metal log.

PC, scene d (100k objects, 25k visible), 3 interleaved reps, medians, ms. **Before the band fix.** "base" is the old
binary with the cache on. "on-off" is the median of the paired differences of the new binary.

| RHI, case | CPU base / off / on | CPU on-off | GPU base / off / on | GPU on-off | scope base / new |
|---|---|---|---|---|---|
| D3D12 still | 6.90 / 5.41 / 5.08 | -0.33 | 2.71 / 3.66 / 2.71 | -0.95 | 2.05 / 0.003 |
| D3D12 fly | 7.15 / 4.78 / 4.77 | +0.04 | 3.13 / 3.64 / 3.15 | -0.50 | 2.09 / 0.020 |
| D3D12 spin | 7.14 / 4.69 / 4.72 | +0.05 | 3.78 / 3.59 / 3.78 | +0.19 | 2.06 / 0.004 |
| D3D11* still | 6.74 / 4.49 / 4.37 | -0.11 | 2.66 / 3.58 / 2.65 | -0.92 | 2.04 / 0.002 |
| D3D11* fly | 6.94 / 4.50 / 4.50 | +0.03 | 3.00 / 3.54 / 3.04 | -0.51 | 2.04 / 0.005 |
| D3D11* spin | 6.88 / 4.50 / 4.51 | +0.01 | 3.68 / 3.46 / 3.61 | +0.15 | 2.03 / 0.003 |
| Vulkan still | 8.63 / 10.93 / 8.26 | -2.67 | 7.42 / 10.88 / 8.20 | -2.68 | 2.30 / 0.177 |
| Vulkan fly | 9.00 / 10.85 / 8.73 | -2.11 | 7.90 / 10.79 / 8.64 | -2.14 | 2.42 / 0.198 |
| Vulkan spin | 10.97 / 10.60 / 10.78 | +0.18 | 10.94 / 10.58 / 10.76 | +0.18 | 2.39 / 0.177 |

\* D3D11 with rect copies, i.e. the side branch. On the topic branch D3D11 still draws a moved cascade whole.

Unexplained: Vulkan's GPU p50 with the cache on rose from base to new (still 7.42 -> 8.20, fly 7.90 -> 8.64) in all three
reps, while its CPU p50 and fps improved.

### Mac, rebuilt branch (after the band fix)

Scene: `gen_reference_world.py --count 4000` / `100000`, `dayNightCycle` on at `timeOfDay` 0.3, turning or flying 200
updates, then stopped. Cache off against on, pixels over 8/255 of 1936x1056:

| RHI | turn | fly |
|---|---|---|
| Metal | 0 (off vs off: 1) | 2 |
| Vulkan (MoltenVK) | 2 | 0 |
| OpenGL | 0 (bit equal) | not run |

For scale: the same Metal picture with casters' shadows off differs in 133 213 pixels. Frames drew 63-93 pages of a move.

Metal, 100k casters, turning, 3 interleaved pairs, detailed capture, medians off / on: `Shadow` pass 15.23 / 4.66 ms
(paired -10.60), GPU 26.39 / 25.04 ms (-1.22), **CPU 60.95 / 64.23 ms (+3.54, +1.45 .. +3.83)**. `Metal::ShadowCache` is
2.12 ms of that, but not the tracking: a probe showed `trackObjects` on its short path at 0.06 ms every frame. The rest
of `MetalRenderer::UpdateShadowCache` walks all objects for swaying Masked casters (likely the cost, not timed alone);
GL and Vulkan have the same kind of loop. **So on a Mac with 100k casters the cache still costs CPU time.** Not changed
here (step 28 is the PC).

## Vulkan

* **Radeon iGPU did not start:** `vkAllocateDescriptorSets` for the sky returned -1000069000
  (`VK_ERROR_OUT_OF_POOL_MEMORY`). The pool counted only the samplers each set writes; a set takes every descriptor of
  its layout. NVIDIA over-allocates, AMD does not. With the fix it starts and renders (about 14 fps in scene b); its
  picture looks like the RTX's (5121 px over 8/255, on grid lines and edges).
* **Two validation WARNs:** the foliage TAA velocity twin declared vertex attributes its shader does not read. 0
  validation lines on both GPUs after the fix. Streamline still logs its own WARNs on NVIDIA (third party, not touched).

## test_cluster_build on Windows

15 of 15 cases, 690 assertions, 3 runs; the once flaky case 20 of 20. The flake was `CHECK(left == 0)` with a 1.4x budget,
already fixed by `72bfca058` (1.5x). No code change.

## Open on Windows and the PC backends

1. D3D11 rect copies: fly / spin / still pictures cache off vs on on the side branch, with `HE_SHADOW_CACHE_LOG=1`
   showing partial page counts, plus `HE_GPU_CULL_VERIFY=1` once and `HE_GPU_CULL=0` once. Then merge it.
2. Spin with the band fix: GPU on-off on D3D12, D3D11, Vulkan. If it still loses beyond the rep spread, the next fix is
   one direct pass into the final map for a cascade whose static map is redrawn on consecutive frames.
3. Vulkan 0 validation lines on the final binary (RTX and iGPU).
4. `test_cluster_build`, `test_shadow_cache`, `test_extract_delta` in Debug.

## Handoff

- **Topic / step:** 384, step 28; ends **partial**.
- **Branch / commit:** `claude/project-thread-m36wtj` @ `35c7b73dd` + this doc (pushed); D3D11 rects:
  `claude/project-thread-m36wtj-d3d11-rects` @ `101876725` (pushed, one commit on `35c7b73dd`).
- **Done:** tracking cost gone, diagonal moves draw two bands, Vulkan starts on AMD, the two WARNs fixed.
- **Files touched:** `ShadowCache.cpp` (`begin` bands, `trackObjects`, `trackDirty`, `compareList`), `ShadowCache.h`,
  `VulkanRenderer.cpp` (`createSkyPipeline` pool, the TAA velocity pipelines), one call line in each renderer,
  `tests/test_shadow_cache.cpp`, `tests/test_extract_delta.cpp` (tracking from the dirty list = full compare over 1000
  frames; fails in 38 frames when the old place is not marked), `raw-gpu-driven-step20/{ab,perf}.py` (`HE_AB_OUT`).
- **Verified:** the table and the Mac section above; on the rebuilt branch `test_shadow_cache` 13/13 (393),
  `test_extract_delta` 2/2, `test_cluster_build` 15/15, `test_gpu_scene` 12/12 (Mac, Release).
- **CI of `35c7b73dd`** (run 50948076110): green on all four jobs; all tests pass on Windows (430) and macOS (428).
  The D3D11 side branch (run 50948161957) builds and tests green on Windows; its macOS job was cancelled.
- **Not verified:** the "Open on Windows" list; Debug builds; a full local Mac suite run (stopped after 30 min, idle in
  a polling loop of `test_landscape_world_ui.cpp`, which this branch does not change; likely macOS sleep coalescing).
- **Pending:** the per-frame walk over all objects in the Metal/GL/Vulkan cache update (2.1 ms scope on Metal).
- **Decisions taken:** D3D11 rects stay off the topic branch until seen (an earlier rect attempt gave wrong pictures);
  no runtime cache switch: on the PC the tracking now costs next to nothing, so the loss was fixed instead.
- **Traps:** NN-WS03's worktree still holds an unpushed `6708a900a` and uncommitted edits: take origin, do not push that.
  Its raw series and the old picture runs are in `F:\hw384s28`. On the Mac `timeOfDay` moves the sun only with
  `dayNightCycle` on; at noon the cube scene shows almost no cast shadow and every picture check passes by itself.
- **Next steps:** 1. On NN-WS03: items 1-3 above (`F:\hw384s28\series.py run|table D3D12 D3D11 Vulkan` for item 2).
