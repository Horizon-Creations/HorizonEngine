import sys
import numpy as np
from PIL import Image
# Far image on vs off per backend/view/season: mean |d| (0..255, channel mean) over the far region = the pixels below the
# horizon where on/off differ by > 2 in ANY season (the definition of docs/seasons-landscape-renders-2026-12-06.md round 6).
d = "F:/hw330f/flights"
def load(n): return np.asarray(Image.open(f"{d}/{n}.ppm").convert("RGB"), dtype=np.int16)[345:]
print(f"{'backend view':16} {'spring':>7} {'summer':>7} {'autumn':>7} {'winter':>7}   far px   (Metal r7: oben 4.4/1.8/3.7/3.4, auge 7.1/4.1/6.9/9.1)")
for b in ("D3D11", "D3D12", "Vulkan", "OpenGL"):
    for v in ("oben", "auge"):
        diffs = [np.abs(load(f"fl_{b}_{v}_s{s}") - load(f"nf_{b}_{v}_s{s}")).mean(axis=2) for s in range(4)]
        mask = np.max(diffs, axis=0) > 2
        vals = [x[mask].mean() if mask.any() else 0.0 for x in diffs]
        print(f"{b + ' ' + v:16} " + " ".join(f"{x:7.1f}" for x in vals) + f"   {int(mask.sum())}")
