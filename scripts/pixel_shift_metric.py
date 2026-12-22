#!/usr/bin/env python3
"""pixel_shift_metric — is image B image A moved by at most R pixels?

Usage: scripts/pixel_shift_metric.py A.png B.png [--tol 16] [--radius 1]

A pixel of B passes when some pixel of A within the (2R+1)^2 neighbourhood matches it (every channel within
--tol), and the same both ways. Prints the plain diff count and the pixels that fail in either direction: a cut of
the cluster LOD that is within one pixel of LOD0 fails none beyond what two runs of the same picture do
(gpu-driven step 12 acceptance).
"""
import sys
import numpy as np
from PIL import Image


def load(p):
    return np.asarray(Image.open(p).convert("RGB"), dtype=np.int16)


def unmatched(src, ref, tol, r):
    h, w, _ = src.shape
    ok = np.zeros((h, w), dtype=bool)
    pad = np.pad(ref, ((r, r), (r, r), (0, 0)), mode="edge")
    for dy in range(-r, r + 1):
        for dx in range(-r, r + 1):
            sh = pad[r + dy:r + dy + h, r + dx:r + dx + w]
            ok |= (np.abs(src - sh) <= tol).all(axis=2)
    return ~ok


def main():
    args = sys.argv[1:]
    tol, r = 16, 1
    if "--tol" in args:
        i = args.index("--tol"); tol = int(args[i + 1]); del args[i:i + 2]
    if "--radius" in args:
        i = args.index("--radius"); r = int(args[i + 1]); del args[i:i + 2]
    a, b = load(args[0]), load(args[1])
    diff = int((np.abs(a - b) > tol).any(axis=2).sum())
    fail = unmatched(b, a, tol, r) | unmatched(a, b, tol, r)
    print(f"diff>{tol}: {diff} px, not within {r} px: {int(fail.sum())} px")


if __name__ == "__main__":
    main()
