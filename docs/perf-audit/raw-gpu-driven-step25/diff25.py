import sys
import numpy as np
from PIL import Image
# usage: py -3 diff25.py a:b ...   labels in img\<label>.bmp; compares below the animated sky band (rows >= H/4):
# px over 2 / 8 / 32, the largest difference, and with --png the diff image of the first pair.
import os
here = os.environ.get("DIFF_DIR") or os.path.dirname(os.path.abspath(__file__))   # DIFF_DIR: another step's evidence folder (img\ in it)
def load(l):
    return np.asarray(Image.open(os.path.join(here, "img", l + ".bmp")).convert("RGB"), dtype=np.int16)
for pair in [p for p in sys.argv[1:] if not p.startswith("--")]:
    a, b = pair.split(":")
    A, B = load(a), load(b)
    top = A.shape[0] // 4
    d = np.abs(A - B).max(axis=2)[top:]
    print(f"{a} vs {b}: px>2 {(d > 2).sum()}  px>8 {(d > 8).sum()}  px>32 {(d > 32).sum()}  max {d.max()}  mean {d.mean():.5f}")
    if "--png" in sys.argv:
        Image.fromarray(np.minimum(np.abs(A - B).max(axis=2) * 8, 255).astype(np.uint8)).save(os.path.join(here, f"diff-{a}-vs-{b}.png"))
