import sys
from PIL import Image, ImageChops, ImageStat
# cross-backend: each backend's flight frame against Vulkan's, mean |d| 0..255
d = r"F:\hw330f\flights"
print(f"{'case':14} {'D3D11':>7} {'D3D12':>7} {'OpenGL':>7}  (mean |d| vs Vulkan)")
for v in ("oben", "auge"):
    for s in range(4):
        ref = Image.open(f"{d}/fl_Vulkan_{v}_s{s}.ppm").convert("RGB").crop((0, 345, 1211, 650))
        row = []
        for b in ("D3D11", "D3D12", "OpenGL"):
            im = Image.open(f"{d}/fl_{b}_{v}_s{s}.ppm").convert("RGB").crop((0, 345, 1211, 650))
            row.append(sum(ImageStat.Stat(ImageChops.difference(ref, im)).mean) / 3)
        print(f"{v}_s{s:<9} " + " ".join(f"{x:7.2f}" for x in row))
