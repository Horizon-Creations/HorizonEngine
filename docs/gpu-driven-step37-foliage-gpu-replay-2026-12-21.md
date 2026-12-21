# GPU-driven rendering, step 37: the extract replay covers the GPU foliage layers (2026-12-21)

Spec: Hive topic 384, step 37, a fix step from the gate of step 34 (`docs/gpu-driven-step34-d3d12-foliage-clusters-2026-12-21.md`, Handoff "Next steps" 1).
Problem there: scene a, main-thread foliage (ExtractFoliage + FoliageCull) with the replay on (standing camera, editor default) was
0.113 ms on the GPU path against 0.071 on the CPU path, because the GPU layers re-planned every frame (`FoliageGpuJobs` 0.070 ms).

## What changed

`src/HE_Rendering/src/FoliageExtract.cpp` (`extractFoliage`) and `FoliageExtract.h` (`FoliageLodMemory::Replay::gpu`):
- Every layer the walk reads now also goes into the replay key when it is a GPU layer (`addToKey` for all three routes) plus one
  word for its route: 0 clusters, 1 candidate (record without jobs), 2 GPU store. A layer that becomes eligible, or a switch of
  `foliageGpuWanted`, therefore changes the key. All inputs of `gpuRecordOf`/`emitGpuJobs` (parent, flags, distances, levels, camera)
  were in `addToKey` already for the cluster layers.
- The GPU layers' planning (`FoliageGpuJobs`) moved behind the replay decision. On a hit `out.foliageGpu = replay->gpu` (the
  candidate records and the GPU layers' jobs) and the stats come from the record whole (the old "keep this frame's GPU counters"
  patch is gone). Recording copies `out.foliageGpu` once, at the same point as the objects (second walk with the key, when the level
  memory has settled: a straddler's `had` is already `kFoliageGpuLevels` then).
- `HE_FOLIAGE_MEMO=0` switches the replay off as before.

## Measured (RTX 4070, D3D12, hidden window, scene a = 1M plants, still camera, `AntiAliasing=0`, 3 interleaved reps, per-frame p50 ms)

Runner: `docs/perf-audit/raw-gpu-driven-step37/run37.py` (step 34's `ab34.py`, own output folder), `scopes37.py f37A f37C r37A r37C`.
Foliage = ExtractFoliage + D3D12::FoliageCull (FoliageCluster 0, no DAG in scene a). Raw runs are not committed (48 MB).

| main-thread foliage | GPU path r1 / r2 / r3 | GPU median | CPU path r1 / r2 / r3 | CPU median |
|---|---|---|---|---|
| replay on (editor default) | 0.066 / 0.045 / 0.060 | **0.060** | 0.076 / 0.071 / 0.070 | **0.071** |
| replay off (`HE_FOLIAGE_MEMO=0`, moving camera) | 0.127 / 0.101 / 0.092 | 0.101 | 0.245 / 0.238 / 0.223 | 0.238 |

Replay on: GPU path below the CPU path in 3 of 3 pairs (was 0.113 vs 0.071). `FoliageGpuJobs` is 0 on replayed frames (was 0.070);
ExtractFoliage 0.052 is the component walk, the key and the record copy. Replay off is unchanged against step 34 (0.105 then).
GPU frame p50 (paired): 6.17 vs 7.76 ms (on), 6.62 vs 7.39 (off); not a claim of this step, the GPU work did not change. Debug layer
lines 0 in all runs (`results.csv`).

Unit: `test_foliage_cluster` "GPU foliage records: a standing camera replays the jobs, a moved camera or a layer changing route does
not" (the replayed jobs equal a walked extract's field by field; moved camera, layer back to clusters: no replay), plus the
existing straddler/kernel-equality case, whose third walk is now a replay.

## Handoff

- **Topic / step:** 384, step 37. Branch claude/project-thread-m36wtj.
- **Done:** GPU layers in the replay key and in the replay (above); test; measurement.
- **Files:** `FoliageExtract.cpp` `extractFoliage` (route word in the layer loop ~l. 1006, GPU planning after the replay decision),
  `FoliageExtract.h` `Replay::gpu`, `tests/test_foliage_cluster.cpp` (new case before the step 25 bench).
- **Verified:** the numbers above (3 interleaved reps each, deployed editor built from this tree); the new test and the foliage/
  instancing cases (111) green with scratch APPDATA; full `he_tests` run (see the result post for the count).
- **Not verified:** other backends (Vulkan/Metal share this extract; not captured); a scene with many GPU layers (a record copy
  per replayed frame is a `std::vector<FoliageGpuLayer>` copy with its jobs, small in scene a); a standing camera while the
  terrain streams new stores (the key compares store identity, as for the cluster layers).
- **Decisions:** replay stays keyed on content, no serial; the record is taken from the second walk as for clusters.
- **Traps:** the replay's copy of `out.foliageGpu` must stay after `emitGpuJobs` in the record path (candidates are pushed in the
  layer loop and are part of the record); a new input of the GPU planning goes into `addToKey`, like for the clusters.
- **Next steps:** step 34's 2 to 4 (1M-plant DAG scene timing, TAA route, old/new binary A/B) are unchanged.
