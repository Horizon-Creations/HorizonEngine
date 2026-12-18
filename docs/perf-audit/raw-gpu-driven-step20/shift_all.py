"""Step 20 (topic 384): the whole floating-origin shift matrix, then the picture table.

  python shift_all.py [rhi ...]

Per backend and case (base: sky + clouds + sun shadows; post: + TAA, motion blur, SSR) the runs of shift.py are
  new-n1, new-n2   the build under test, no shift, twice: the noise floor (the control)
  new-s            the build under test, one 1000 m shift at frame 150
  old-n, old-s     the same two runs with the runtime from before the D3D fixes: the negative control
and two captures each, cap 151 (the frame the shift happens in) and cap 160 (ten frames later). The table compares every
shift picture with the no-shift picture of the same build and cap: "px>2 / px>8 / px>32 / max" of 255.
"""
import subprocess
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
OUT = Path(r"F:\hw384s")
# Without the Streamline / DLSS / FSR / XeSS DLLs: with them the exported game never leaves the process on D3D12 and Vulkan
# after "Application shutdown complete" (a zombie with one thread, 250 MB each, TerminateProcess does not end it).
NEW, OLD = r"F:\hw384s\exp_nosl", r"F:\hw384s\exp_old_nosl"


def load(p):
    with open(p, "rb") as f:
        f.readline()
        w, h = map(int, f.readline().split())
        f.readline()
        return np.frombuffer(f.read(), np.uint8).reshape(h, w, 3).astype(np.int16)


def diff(a, b):
    pa, pb = OUT / "img" / f"{a}.ppm", OUT / "img" / f"{b}.ppm"
    if not (pa.exists() and pb.exists()):
        return "missing"
    d = np.abs(load(pa) - load(pb)).max(axis=2)
    return f"{int((d > 2).sum())}/{int((d > 8).sum())}/{int((d > 32).sum())}/{int(d.max())}"


def main():
    rhis = sys.argv[1:] or ["D3D12", "D3D11", "Vulkan"]
    rows = []
    for rhi in rhis:
        for case in ("base", "post"):
            for cap in ("151", "160"):
                runs = [("new-n1", NEW, 0), ("new-n2", NEW, 0), ("new-s", NEW, 1)]
                if rhi != "Vulkan":   # Vulkan was right before; its old runtime is the new one
                    runs += [("old-n", OLD, 0), ("old-s", OLD, 1)]
                for name, exp, sh in runs:
                    tag = f"{rhi}-{case}-{cap}-{name}"
                    r = subprocess.run([sys.executable, str(HERE / "shift.py"), exp, rhi, case, str(sh), cap, tag],
                                       capture_output=True, text=True)
                    print(r.stdout.strip() or r.stderr.strip()[-300:], flush=True)
                t = lambda n: f"{rhi}-{case}-{cap}-{n}"
                rows.append((rhi, case, cap, diff(t("new-n1"), t("new-n2")), diff(t("new-n1"), t("new-s")),
                             diff(t("old-n"), t("old-s")) if rhi != "Vulkan" else "-",
                             diff(t("old-n"), t("new-n1")) if rhi != "Vulkan" else "-"))
    lines = ["| backend | case | cap | no-shift x2 (control) | NEW: shift vs no shift | OLD: shift vs no shift | no shift: old vs new |",
             "|---|---|---|---|---|---|---|"]
    lines += [f"| {' | '.join(r)} |" for r in rows]
    (OUT / "shift_table.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
