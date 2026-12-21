"""Step 27: picture A/B of the step's OpenGL captures (img/*.ppm | *.bmp), per-channel absolute difference.

  py diff27.py <a> <b> [<a> <b> ...] [--png]      # names without extension, files in img/

Reported per pair: pixels whose largest channel differs by more than 2 and by more than 8 (of 0..255), the maximum and the mean
absolute difference, over the whole frame and below the top quarter (the animated sky band is the known noise). Controls first
(same path twice, shadows off, the base editor against HE_GPU_CULL=0), then the A/B: the GPU's append order and the CPU's differ
(atomics), so equal-depth triangles can tie differently - 0 px is not the criterion for CPU vs GPU, the A/B must stay inside what the
controls show. --png writes diff-<a>-vs-<b>.png (x16).
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent


def load(name):
    for ext in (".bmp", ".ppm"):
        p = HERE / "img" / f"{name}{ext}"
        if p.exists():
            return np.asarray(Image.open(p).convert("RGB")).astype(np.int16)
    raise FileNotFoundError(name)


def cmp(a, b, png=False):
    x, y = load(a), load(b)
    if x.shape != y.shape:
        return f"{a} vs {b}: size differs {x.shape} {y.shape}"
    d = np.abs(x - y).max(axis=2)
    q = d[d.shape[0] // 4:]
    out = (f"{a} vs {b}: px>2 {int((d > 2).sum())}  px>8 {int((d > 8).sum())}  max {int(d.max())}  mean {d.mean():.4f}"
           f"  | below sky band: px>2 {int((q > 2).sum())}  px>8 {int((q > 8).sum())}  max {int(q.max())}  mean {q.mean():.4f}  of {q.size} px")
    if png:
        Image.fromarray(np.clip(d * 16, 0, 255).astype(np.uint8)).save(HERE / f"diff-{a}-vs-{b}.png")
    return out


def main():
    args = [a for a in sys.argv[1:] if a != "--png"]
    for a, b in zip(args[::2], args[1::2]):
        print(cmp(a, b, "--png" in sys.argv))


if __name__ == "__main__":
    main()
