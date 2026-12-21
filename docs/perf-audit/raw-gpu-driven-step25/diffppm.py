import sys
import numpy as np
from PIL import Image
# usage: py -3 diffppm.py <labelA>:<labelB> ...   labels are img\D3D12-a-<case>-c<cache><tag>-img-r<rep>.ppm without the extension
import os
here = os.environ.get("DIFF_DIR") or os.path.dirname(os.path.abspath(__file__))   # DIFF_DIR: another step's evidence folder (img\ in it)
def load(l):
    return np.asarray(Image.open(os.path.join(here, "img", l + ".ppm")).convert("RGB"), dtype=np.int16)
for pair in sys.argv[1:]:
    a, b = pair.split(":")
    d = np.abs(load(a) - load(b)).max(axis=2)
    print(f"{a} vs {b}: px>2 {(d > 2).sum()}  px>8 {(d > 8).sum()}  px>32 {(d > 32).sum()}  max {d.max()}")
