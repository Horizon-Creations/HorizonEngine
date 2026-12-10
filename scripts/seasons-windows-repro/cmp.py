import sys
from PIL import Image, ImageChops
# py cmp.py A.bmp B.bmp [y0]  -> differing pixels, max step, per region (whole frame and from row y0 down = ground)
a = Image.open(sys.argv[1]).convert("RGB"); b = Image.open(sys.argv[2]).convert("RGB")
y0 = int(sys.argv[3]) if len(sys.argv) > 3 else 400
assert a.size == b.size, (a.size, b.size)
def stat(box, label):
    d = ImageChops.difference(a.crop(box), b.crop(box))
    px = d.load(); n = 0; mx = 0
    for y in range(d.size[1]):
        for x in range(d.size[0]):
            m = max(px[x, y])
            if m: n += 1; mx = max(mx, m)
    print(f"{label}: {n} differing px, max {mx}")
w, h = a.size
stat((0, 0, w, h), "whole")
stat((0, y0, w, h), f"ground (rows >= {y0})")
