import sys
import numpy as np
from PIL import Image
# usage: diff.py a:b ...   (labels in F:\hw384q\out\img\<label>.dump.bmp; px counts above 2 / 8 / 32 and the largest difference)
def load(l):
    return np.asarray(Image.open(rf"F:\hw384q\out\img\{l}.dump.bmp").convert("RGB"), dtype=np.int16)
for pair in sys.argv[1:]:
    a, b = pair.split(":")
    d = np.abs(load(a) - load(b)).max(axis=2)
    print(f"{a} vs {b}: px>2 {(d > 2).sum()}  px>8 {(d > 8).sum()}  px>32 {(d > 32).sum()}  max {d.max()}")
