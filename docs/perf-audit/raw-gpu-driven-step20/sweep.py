"""Step 20 (topic 384): the shadow cache picture A/B of one backend, every run an `ab.py` start.

  python sweep.py <rhi> <scenes, e.g. abd> [--tag gc1 --env HE_GPU_CULL=1] [--cases still,fly,spin]

For every scene and case: two reps, each cache 0 then cache 1 (interleaved), so the off/off and on/on controls and the
four off/on pairs exist for `abtable.py <rhi>`. Appends one line per run to sweep_<rhi>.log.
"""
import argparse
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rhi")
    ap.add_argument("scenes")
    ap.add_argument("--tag", default="")
    ap.add_argument("--env", action="append", default=[])
    ap.add_argument("--cases", default="still,fly,spin")
    ap.add_argument("--cap", default="450")
    ap.add_argument("--stop", default="200", help="HE_PERF_CAM_STOP: a fast backend loads the scene late in frames, stop after it")
    a = ap.parse_args()
    log = HERE / f"sweep_{a.rhi}{a.tag}.log"
    for scene in a.scenes:
        for case in a.cases.split(","):
            for rep in ("1", "2"):
                for cache in ("0", "1"):
                    cmd = [sys.executable, str(HERE / "ab.py"), a.rhi, scene, case, cache, rep, "--cap", a.cap, "--stop", a.stop]
                    if a.tag:
                        cmd += ["--tag", a.tag]
                    for e in a.env:
                        cmd += ["--env", e]
                    r = subprocess.run(cmd, capture_output=True, text=True)
                    with open(log, "a", encoding="utf-8") as fh:
                        fh.write((r.stdout or "").strip()[:240] + "\n")
    with open(log, "a", encoding="utf-8") as fh:
        fh.write("SWEEP DONE\n")


if __name__ == "__main__":
    main()
