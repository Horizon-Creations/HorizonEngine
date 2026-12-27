"""tab.py <tagA> <tagB> ...: medians per rhi/scene/view of the perf rows, and the paired differences to the first tag (median of the reps' pairs, min..max)"""
import csv,statistics as st,sys
R=[r for r in csv.DictReader(open("F:/hw384x/runs.csv",newline="")) if r["pic"]=="0" and r["rc"]=="0"]
tags=sys.argv[1:]; K={}
for r in R:
    if r["tag"] in tags: K.setdefault((r["scene"],r["view"],r["rhi"]),{}).setdefault(r["tag"],{})[r["rep"]]=r
f=lambda r,k: float(r[k]) if r.get(k) else float("nan")
for key in sorted(K):
    base=K[key].get(tags[0],{})
    for t in tags:
        v=K[key].get(t)
        if not v: continue
        m=lambda k: st.median(f(r,k) for r in v.values())
        d=[f(v[i],"gpu50")-f(base[i],"gpu50") for i in v if i in base]
        print(*key,f"{t:8s} n={len(v)} cpu {m('cpu50'):.2f}/{m('cpu99'):.2f} gpu {m('gpu50'):.2f}/{m('gpu99'):.2f} draws {m('draws'):.0f} vram {m('vramMB'):.0f}",
              f"dGPU {st.median(d):+.2f} [{min(d):+.2f}..{max(d):+.2f}]" if d and t!=tags[0] else "")
