"""Pixel difference of two P6 captures: pixels with a max-channel difference over 2, 8 and 32 (/255), and the max.

  python ppmdiff.py a.ppm b.ppm [out.png]      (out.png: the difference x8, for a look)
"""
import sys

import numpy as np


def load(p):
    if str(p).lower().endswith(".bmp"):
        from PIL import Image
        return np.asarray(Image.open(p).convert("RGB")).astype(np.int16)
    with open(p, "rb") as f:
        assert f.readline().strip() == b"P6"
        w, h = map(int, f.readline().split())
        f.readline()
        return np.frombuffer(f.read(), np.uint8).reshape(h, w, 3).astype(np.int16)


def main():
    a, b = load(sys.argv[1]), load(sys.argv[2])
    if a.shape != b.shape:
        print("SIZE MISMATCH", a.shape, b.shape)
        return
    d = np.abs(a - b).max(axis=2)
    print(f"px>2 {int((d > 2).sum())}  px>8 {int((d > 8).sum())}  px>32 {int((d > 32).sum())}  max {int(d.max())}")
    if len(sys.argv) > 3:
        from PIL import Image
        Image.fromarray(np.clip(d * 8, 0, 255).astype(np.uint8)).save(sys.argv[3])


if __name__ == "__main__":
    main()
