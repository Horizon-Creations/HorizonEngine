"""Step 27: paired deltas of the perf-<scene>-<base|newcpu|newgpu|newnocount>-r<N> rows in results27.csv (interleaved reps, paired deltas).

  python pairs27.py [b|d ...]

Per metric and rep: base, newcpu (this step's editor with HE_GPU_CULL=0: must equal base), newgpu (HE_GPU_CULL=1, the shadow views
with the count draw), newnocount (HE_GPU_CULL=1 HE_GL_INDIRECT_COUNT=0: the plain multi-draw); then the deltas newcpu - base (the
control), newgpu - newcpu (the flag alone), newgpu - base (before/after the step) and newgpu - newnocount (the count draw alone) of
the same rep, and their median. cpu_work = cpuMs p50 - WaitFrame p50 (WaitFrame sits inside Render).
"""
import csv
import statistics as st
import sys
from pathlib import Path

rows = {r["label"]: r for r in csv.DictReader(open(Path(__file__).resolve().parent / "results27.csv", encoding="utf-8-sig"))}
METRICS = ["gpu_p50", "cpu_work_p50", "cpu_p50", "shadow_cpu_p50", "shadow_gpu_avg", "scene_gpu_avg", "shadow_gpu_cull_p50",
           "camera_gpu_cull_p50", "cull_dispatch_p50", "fps", "vram_mb"]
TAGS = ("base", "newcpu", "newgpu", "newnocount")


def num(r, k):
    try:
        return float(r[k])
    except (KeyError, ValueError, TypeError):
        return None


for scene in sys.argv[1:] or ["b", "d"]:
    reps = sorted({int(l.rsplit("-r", 1)[1]) for l in rows if l.startswith(f"perf-{scene}-base-r")})
    print(f"== scene {scene}  reps {reps}")
    for m in METRICS:
        series = {t: [num(rows.get(f"perf-{scene}-{t}-r{n}", {}), m) for n in reps] for t in TAGS}
        if all(v is None for v in series["base"]):
            continue
        fmt = lambda xs: [None if x is None else round(x, 3) for x in xs]
        print(f"  {m:20s} " + "  ".join(f"{t} {fmt(series[t])}" for t in TAGS))
        for a, b in (("base", "newcpu"), ("newcpu", "newgpu"), ("base", "newgpu"), ("newnocount", "newgpu")):
            d = [y - x for x, y in zip(series[a], series[b]) if x is not None and y is not None]
            if d:
                print(f"  {'':20s}   {b} - {a}: {fmt(d)}  median {st.median(d):+.3f}")
