import csv, sys, statistics as st
rows = {r['label']: r for r in csv.DictReader(open(sys.argv[1] + '/runs.csv'))}
R = ["D3D12", "D3D11", "Vulkan", "OpenGL"]
def v(r, s, k, rep): return float(rows[f"{r}-{s}-r{rep}"][k])
def line(vals):
    m = st.median(vals); return " / ".join(f"{x:.2f}" for x in vals), f"{(max(vals)-min(vals))/m*100:.1f} %"
for k, name in (("gpuMs_p50", "GPU"), ("cpuMs_p50", "CPU")):
    print(f"\n{name} p50 ms r1/r2/r3, spread, paired delta vs D3D12 (median of per-rep differences)")
    print("| Scene | Backend | r1 / r2 / r3 | spread | delta vs D3D12 | fps (3 reps) |\n|---|---|---|---|---|---|")
    for s in "abcd":
        for r in R:
            vals = [v(r, s, k, i) for i in (1, 2, 3)]
            a, sp = line(vals)
            d = "-" if r == "D3D12" else f"{st.median([v(r,s,k,i)-v('D3D12',s,k,i) for i in (1,2,3)]):+.2f}"
            fps = " / ".join(f"{v(r,s,'fps',i):.0f}" for i in (1, 2, 3))
            print(f"| {s} | {r} | {a} | {sp} | {d} | {fps} |")
print("\nVRAM used MB (range over 3 reps) / budget")
for s in "abcd":
    print(f"| {s} | " + " | ".join(f"{r}: {min(v(r,s,'vramUsedMB',i) for i in (1,2,3)):.0f}-{max(v(r,s,'vramUsedMB',i) for i in (1,2,3)):.0f}/{v(r,s,'vramBudgetMB',1):.0f}" for r in R) + " |")
