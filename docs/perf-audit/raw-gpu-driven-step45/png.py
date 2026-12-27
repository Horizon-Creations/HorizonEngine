"""png.py a.ppm [b.ppm ...] -> out sheet (side by side, scaled) ; png.py --diff a b  -> px>2 / >8 / >32 / max, rmse"""
import sys
from PIL import Image, ImageChops
import numpy as np
R="F:/hw384x/raw/"
def op(n): return Image.open(n if ":" in n else R+n+("" if n.endswith(".ppm") else ".ppm")).convert("RGB")
a=sys.argv[1:]
if a[0]=="--diff":
    x,y=(np.asarray(op(n)).astype(int) for n in a[1:3])
    top=int(a[3]) if len(a)>3 else 0
    d=abs(x-y)[top:].max(2); print(a[1],"vs",a[2],"px>2",(d>2).sum(),">8",(d>8).sum(),">32",(d>32).sum(),"max",d.max(),"rmse %.2f"%np.sqrt(((x-y)[top:]**2).mean()),"colours",len(np.unique(x.reshape(-1,3)[::17],axis=0)))
else:
    im=[op(n) for n in a[1:]]; w=int(a[0]); im=[i.resize((w,i.height*w//i.width)) for i in im]
    c=2 if len(im)>1 else 1; rows=(len(im)+c-1)//c; o=Image.new("RGB",(w*c,im[0].height*rows))
    for k,i in enumerate(im): o.paste(i,((k%c)*w,(k//c)*im[0].height))
    o.save("F:/hw384x/sheet.png"); print(o.size)
