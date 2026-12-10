import sys
from PIL import Image, ImageChops, ImageStat
# mean |delta| (0..255, per channel mean) of each backend's frame against Vulkan's, whole frame; names sn_<backend>_<case>.bmp
shots = sys.argv[1] if len(sys.argv) > 1 else r"F:\hw330f\shots"
cases = [f"{g}_s{s}{suf}" for g in ("Mountains", "Grassland", "Forest") for s in range(4) for suf in ("",)]
cases += [f"Mountains_s{s}_rvt" for s in range(4)] + ["Mountains_to3_rvt"]
print(f"{'case':24} {'D3D11':>8} {'D3D12':>8} {'OpenGL':>8}   (mean |d| vs Vulkan; max d in brackets)")
for c in cases:
    ref = Image.open(f"{shots}\\sn_Vulkan_{c}.bmp").convert("RGB")
    row = []
    for b in ("D3D11", "D3D12", "OpenGL"):
        im = Image.open(f"{shots}\\sn_{b}_{c}.bmp").convert("RGB")
        d = ImageChops.difference(ref, im)
        m = sum(ImageStat.Stat(d).mean) / 3
        row.append(f"{m:5.2f}({max(d.getextrema(), key=lambda e: e[1])[1]:3d})")
    print(f"{c:24} " + " ".join(f"{r:>9}" for r in row))
