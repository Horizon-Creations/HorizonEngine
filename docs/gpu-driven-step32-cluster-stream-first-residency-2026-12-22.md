# GPU-driven step 32: first-residency ClusterStream frames under 1 ms (2026-12-22)

Follow-up to step 24 ("Pool reserve"), which left the worst `D3D12::ClusterStream` frame at 0.93-1.42 ms.

## What was in the slow frame (temporary scopes, not committed)

| part | ms | when |
|---|---|---|
| zero-fill of a pool growth (`resize(n, 0)`, first-touch page faults) | 0.5-1.4 | the 3-4 growth ticks |
| `free` of a page read's decoded vertices / triangles (heap decommit) | 0.45-1.1 | one tick, about the 15th |
| one page's copy | 0.02-0.1 | 3 pages a tick |

The page decode was not on the main thread for pak pages (the read job does it), and a closure overshooting the 1 MB budget
(6 pages in one tick) cost 0.25 ms: both left as they are.

## The change (`ClusterArena`)

* `verts` / `indices` use `HE::NoInitAllocator`: a growth no longer writes what it adds. A free range is never drawn.
* `loadPage` hands the read's buffers (vertices, triangles, entry bytes) to a `ClusterPageFree` job.
* Growth steps and `dirty` are unchanged (smaller steps would mean more whole re-uploads).

## Measured (exported `ClusterSpheres`, D3D12, RTX 4070, Release, hidden 1280x720, 400 frames, stream log off)

`HE_PROFILE_CAPTURE` runs through step 24's `run_game.ps1`, not `he_perf_capture` (its suite has no paged-cluster scene).

| | before | after |
|---|---|---|
| `ClusterStream` worst, 6 interleaved pairs | 1.18-2.40 ms | 0.20-0.83 ms |
| `ClusterStream` worst, final binary, 4 runs | - | 0.19-0.27 ms |
| `ClusterSelect` (contains the stream) summed over frames 0-29, mean of 6 | 42.6 ms | 41.4 ms |
| peak working set | 653-663 MB | 650-661 MB |

4 more pairs after the test run: worst 1.24-1.97 ms before, 0.20-0.44 ms after; the `ClusterSelect` sum averaged 74 ms before
and 72 ms after. That sum swings about 35-138 ms with the machine's load in both builds, so only paired runs compare.
Frame 300 (`HE_CAPTURE_FRAME=300`), before vs after: 0 px > 32 (max 11; before vs before max 10), so no unfilled pool is drawn.

Same residency before and after (47 of 98 pages at 512 MB, 29 at 12 MB), no errors in the logs. The untouched tail of a growth
is now first touched by the whole re-upload that the same growth triggers; the `ClusterSelect` sum shows no rise from it.

## Handoff

- **Topic / step:** 384, step 32.
- **Done:** criterion met: every after-run's worst frame is under 1 ms (highest 0.83 ms, at frame 3, probably the burst of read requests).
- **Witness:** script `F:\hw384u\run_game.ps1`, export `F:\hw384u\exp` (on NN-WS03, not in the repo).
- **Files:** `ClusterArena.h` l. 22 `NoInitAllocator`, `ClusterArena.cpp` `alloc` (Grow) and the end of `loadPage`.
- **Verified:** full ctest, 430 tests: all pass but `test_input_gamepad` (known: a real pad on NN-WS03); `test_engine_api_direct`
  failed once under `-j8` and passed alone, `sdk_example_project` passes when ctest runs inside vcvars.
  `ClusterArena.cpp` syntax-checked with `/MDd /D_DEBUG` (no Debug test run). Evict + read again through the changed
  `loadPage`: "ClusterArena: a packed DAG's pages come from the pack as the cut wants them".
- **Not verified:** Metal compile (it only uses `.data()` / `.size()` on the pools), Linux, Vulkan timings.
- **Pending:** a growth still re-uploads the whole pool in every backend (`ClusterSelect` 15-50 ms in those frames); on pools
  far above this witness's 20 MB that upload is the hitch to fix, by uploading only new ranges into GPU buffers with room.
- **Traps:** `HE_CLUSTER_STREAM_LOG` is checked for presence (`=0` still logs, inside the scope). `HorizonGame` exports keep
  their own `HorizonEngine.dll`: copy `engine_bundle/HorizonEngine.dll` in.
