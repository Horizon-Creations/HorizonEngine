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
