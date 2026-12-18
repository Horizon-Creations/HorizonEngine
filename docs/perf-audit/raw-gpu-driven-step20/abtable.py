"""Table of the shadow cache picture A/B: for every (rhi, scene, case, gpu-cull tag) the off/off and on/on controls and
the four off/on pairs, as 'px>8 / px>32 / max' (px = pixels whose max channel differs over the threshold, of 255).

  python abtable.py <rhi> [--thr 8]
Needs img/<rhi>-<scene>-<case>-c<0|1><tag>-img-r<1|2>.ppm from ab.py (two reps each of cache 0 and cache 1).
"""
import sys
from pathlib import Path

import numpy as np

from ppmdiff import load

IMG = Path(__file__).resolve().parent / "img"


def d(a, b):
    x = np.abs(load(a) - load(b)).max(axis=2)
    return f"{int((x > 8).sum())}/{int((x > 32).sum())}/{int(x.max())}"


def main():
    rhi = sys.argv[1]
    print("| scene | case | tag | off/off | on/on | off1/on1 | off1/on2 | off2/on1 | off2/on2 |")
    print("|---|---|---|---|---|---|---|---|---|")
    for scene in "abd":
        for case in ("still", "fly", "spin"):
            for tag in ("", "gc1", "clod", "trk", "gcdef", "gc0"):   # trk: after the trackObjects rewrite; gcdef / gc0: the tip's default
                # GPU-driven path / HE_GPU_CULL=0 (the CPU-culled path)
                p = lambda c, r: IMG / f"{rhi}-{scene}-{case}-c{c}{tag}-img-r{r}.ppm"
                if not all(p(c, r).exists() for c in "01" for r in "12"):
                    continue
                print(f"| {scene} | {case} | {tag or '-'} | {d(p('0', '1'), p('0', '2'))} | {d(p('1', '1'), p('1', '2'))} | "
                      f"{d(p('0', '1'), p('1', '1'))} | {d(p('0', '1'), p('1', '2'))} | "
                      f"{d(p('0', '2'), p('1', '1'))} | {d(p('0', '2'), p('1', '2'))} |")
    # The GPU-driven path against the CPU-culled one, the shadow cache off and on (the first rep of each).
    print("\n| scene | case | cache | gpu-driven vs HE_GPU_CULL=0 |\n|---|---|---|---|")
    for scene in "abd":
        for case in ("still", "fly", "spin"):
            for c in "01":
                a, b = (IMG / f"{rhi}-{scene}-{case}-c{c}{t}-img-r1.ppm" for t in ("gcdef", "gc0"))
                if a.exists() and b.exists():
                    print(f"| {scene} | {case} | {'on' if c == '1' else 'off'} | {d(a, b)} |")


if __name__ == "__main__":
    main()
