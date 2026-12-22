"""Step 20 (topic 384): paired, interleaved perf reps of the shadow cache on one backend (Vulkan drifts +-1.5 ms run to run).

  python perf.py run   <rhi> <scene> [--reps 3] [--cases still,fly,spin] [--tag T --env K=V]   # ab.py --perf, cache 0 then 1 per rep
  python perf.py table <rhi> <scene> [--tag T]                                                 # median of the per-rep paired deltas

Frame GPU p50 and the `Shadow` GPU pass p50 come from the capture's summary json (ab.py --perf, 400 frames warm-up, 300 measured).
"""
import argparse
import json
import os
import statistics
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
RAW = Path(os.environ.get("HE_AB_OUT") or HERE) / "raw"   # the same override as ab.py


def summary(rhi, scene, case, cache, tag, rep):
    p = RAW / f"{rhi}-{scene}-{case}-c{cache}{tag}-perf-r{rep}.summary.json"
    if not p.exists():
        return None
    d = json.load(open(p))
    shadow = d.get("gpuPassPercentiles", {}).get("Shadow", {}).get("p50")
    return {"gpu": d["gpuMs"]["p50"], "shadow": shadow, "cpu": d["cpuMs"]["p50"], "fps": d["fps"]["avg"]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["run", "table"])
    ap.add_argument("rhi")
    ap.add_argument("scene")
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--cases", default="still,fly,spin")
    ap.add_argument("--tag", default="")
    ap.add_argument("--env", action="append", default=[])
    ap.add_argument("--warmup", default="0", help="frames before the measured ones (a fast backend loads the scene late in frames)")
    a = ap.parse_args()
    cases = a.cases.split(",")
    if a.mode == "run":
        for rep in range(1, a.reps + 1):
            for case in cases:
                for cache in ("0", "1"):
                    cmd = [sys.executable, str(HERE / "ab.py"), a.rhi, a.scene, case, cache, str(rep), "--perf", "--warmup", a.warmup]
                    if a.tag:
                        cmd += ["--tag", a.tag]
                    for e in a.env:
                        cmd += ["--env", e]
                    r = subprocess.run(cmd, capture_output=True, text=True)
                    print((r.stdout or "").strip()[:200], flush=True)
        print("PERF DONE", flush=True)
        return
    print(f"| {a.rhi} scene {a.scene} | case | GPU p50 off / on (ms, per rep) | dGPU median | Shadow p50 off / on (ms) | dShadow median | CPU p50 off / on |")
    print("|---|---|---|---|---|---|---|")
    for case in cases:
        rows = [(summary(a.rhi, a.scene, case, "0", a.tag, r), summary(a.rhi, a.scene, case, "1", a.tag, r)) for r in range(1, a.reps + 1)]
        rows = [(o, n) for o, n in rows if o and n]
        if not rows:
            continue
        g = " ; ".join(f"{o['gpu']:.2f}/{n['gpu']:.2f}" for o, n in rows)
        s = " ; ".join(f"{(o['shadow'] or 0):.3f}/{(n['shadow'] or 0):.3f}" for o, n in rows)
        c = " ; ".join(f"{o['cpu']:.1f}/{n['cpu']:.1f}" for o, n in rows)
        dg = statistics.median(n["gpu"] - o["gpu"] for o, n in rows)
        ds = statistics.median((n["shadow"] or 0) - (o["shadow"] or 0) for o, n in rows)
        print(f"| | {case} | {g} | {dg:+.2f} | {s} | {ds:+.3f} | {c} |")


if __name__ == "__main__":
    main()
