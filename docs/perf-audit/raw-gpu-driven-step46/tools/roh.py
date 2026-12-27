"""roh.py: the raw rows of the series S, M, A (last run per label) into the repo; M's table as Markdown"""
import csv, statistics as st
from pathlib import Path
R = {r["label"]: r for r in csv.DictReader(open("F:/hw384x/runs.csv", newline="")) if r["pic"] == "0" and r["rc"] == "0"}
done = {}
for p in "SMA":
    f = Path(f"F:/hw384x/plans/{p}.done")
    for l in f.read_text().splitlines() if f.exists() else []:
        a = l.split(); g = lambda k, d=None: a[a.index(k) + 1] if k in a else d
        done["-".join(x for x in (a[0], a[1], a[2], g("--proj", "kat_alt").split("_")[1], g("--ed"), g("--gpu"), g("--tag"), "perf", "r" + g("--rep")))] = 1
rows = [R[k] for k in done if k in R]
o = Path("F:/hw384/docs/perf-audit/raw-gpu-driven-step46"); o.mkdir(exist_ok=True)
with (o / "runs.csv").open("w", newline="") as f:
    w = csv.DictWriter(f, rows[0].keys()); w.writeheader(); w.writerows(rows)
K = {}
for r in rows:
    if r["tag"][0] == "M": K.setdefault((r["scene"], r["view"], r["rhi"]), {}).setdefault(r["tag"], {})[r["rep"]] = r
F = lambda r, k: float(r[k]) if r[k] else float("nan")
print("| Scene | API | route | runs | CPU p50 / p99 | GPU p50 / p99 | GPU delta to the CPU path | camera triangles | draws | VRAM MB |\n|---|---|---|---|---|---|---|---|---|---|")
N = {"Mcpu": "before, CPU path", "Malt": "before, GPU path", "Mneu": "**now**", "Mocc": "now, occlusion on"}
for k in sorted(K, key=lambda k: (k[0] != "dorf", k)):
    for t in N:
        v = K[k].get(t)
        if not v: continue
        b = K[k].get("Mcpu", {}); d = [F(v[i], "gpu50") - F(b[i], "gpu50") for i in v if i in b]
        m = lambda c: st.median(F(r, c) for r in v.values())
        c = next((r["clu_camera"] for r in v.values() if r["clu_camera"]), "")
        print(f"| `{k[0]} {k[1]}` | {k[2]} | {N[t]} | {len(v)} | {m('cpu50'):.2f} / {m('cpu99'):.2f} | {m('gpu50'):.2f} / {m('gpu99'):.2f} | " +
              (f"{st.median(d):+.2f} [{min(d):+.2f}..{max(d):+.2f}]" if d and t != "Mcpu" else "") + f" | {c} | {m('draws'):.0f} | {m('vramMB'):.0f} |")
