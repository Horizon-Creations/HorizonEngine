"""Step 22: paired deltas (new - base) of the perf-<scene>-<base|new>-r<N> rows in results22.csv (Connor's rule: interleaved reps, paired deltas).

  python pairs22.py
"""
import csv
import statistics as st
from pathlib import Path

rows = {r["label"]: r for r in csv.DictReader(open(Path(__file__).resolve().parent / "results22.csv", encoding="utf-8-sig"))}
METRICS = ["gpu_p50", "cpu_p50", "fps", "vram_mb", "instance_upload_bytes"]


def num(r, k):
    try:
        return float(r[k])
    except (KeyError, ValueError):
        return None


for scene in ("b", "d"):
    reps = sorted({int(l.rsplit("-r", 1)[1]) for l in rows if l.startswith(f"perf-{scene}-base-r")})
    print(f"== scene {scene}  reps {reps}")
    for m in METRICS:
        pairs = []
        for n in reps:
            b, w = rows.get(f"perf-{scene}-base-r{n}"), rows.get(f"perf-{scene}-new-r{n}")
            if b and w and num(b, m) is not None and num(w, m) is not None:
                pairs.append((num(b, m), num(w, m)))
        if not pairs:
            continue
        d = [w - b for b, w in pairs]
        print(f"  {m:22s} base {[round(b, 3) for b, _ in pairs]}  new {[round(w, 3) for _, w in pairs]}  "
              f"delta {[round(x, 3) for x in d]}  median delta {st.median(d):+.3f}")
    gs = [num(rows[f"perf-{scene}-new-r{n}"], "gpuscene_p50_ms") for n in reps if f"perf-{scene}-new-r{n}" in rows]
    print(f"  D3D12::GpuScene scope p50 ms (new only, per rep): {gs}")
