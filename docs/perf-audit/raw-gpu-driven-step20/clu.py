"""Step 20 (topic 384): a HE_DUMP_* witness scene inside a LONG editor run (the GPU-driven path engages only there).

  python clu.py <label> <rhi> [K=V ...]        K=V: an environment variable of the run (HE_DUMP_CLUSTERTEST=6 HE_CLUSTER_LOD=1 ...)

`dump.py` renders one frame and quits: on this machine that frame takes the plain path (no GPU camera cull, no cluster
select, "8-light resolve" in the log), so pictures from it say nothing about the GPU-driven code. Here the witness scene is
built by the dump hook (HE_DUMP_PATH, HE_DUMP_QUIT=0) and the editor keeps running through he_perf_capture.py: frame 450 is
photographed, the log shows the cluster selection ("cluster LOD (camera ...) n triangles selected"). Prints the validation
line count, the ERROR lines, the last cluster-select line and whether the picture exists: img/<label>.ppm, raw/<label>.log.
"""
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
ED = os.environ.get("HE_AB_EDITOR", r"F:\hw384t\deploy\Editor\HorizonEditor.exe")
PROJ = r"F:\hw384x\proj\Test\Test.heproj"
SCENE = r"F:\hw384x\scenes\b.hescene"


def main():
    label, rhi, extra = sys.argv[1], sys.argv[2], sys.argv[3:]
    ppm = HERE / "img" / f"{label}.ppm"
    ppm.unlink(missing_ok=True)
    env = ["HE_HIDDEN_WINDOW=1", "HE_BACKGROUND_FPS=0", "HE_SKY_TIME=30", "HE_GPU_DEBUG=1", "HE_CLUSTER_STATS=1",
           f"HE_DUMP_PATH={HERE / 'img' / (label + '.dump.bmp')}", "HE_DUMP_QUIT=0", "HE_DUMP_AA=0",
           "HE_CAPTURE_FRAME=450", f"HE_CAPTURE_PATH={ppm}"] + extra
    cmd = [sys.executable, str(REPO / "scripts" / "he_perf_capture.py"), "--label", label,
           "--out", str(HERE / "raw"), "--rhi", rhi, "--warmup", "460", "--frames", "4",
           "--editor", ED, "--cfgdir", r"F:\hw384x\cfg", "--timeout", "600"]
    if os.environ.get("HE_AB_COUNTERS") != "1":
        cmd.append("--no-counters")
    # HE_AB_SCENE=none: no project, an empty editor world: a witness that needs the only Terrain of the scene (the foliage
    # field is converted to a tile landscape, "more than one Terrain: one tile world can take one" otherwise).
    if os.environ.get("HE_AB_SCENE") != "none":
        cmd += ["--project", PROJ, "--scene", SCENE]
    for e in env:
        cmd += ["--env", e]
    r = subprocess.run(cmd, capture_output=True, text=True)
    log = HERE / "raw" / f"{label}.log"
    text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    val = len(re.findall(r"Vulkan validation:|D3D12 debug layer:|OpenGL debug \[", text))
    errs = sorted({re.sub(r"^\[[^]]*\] ", "", l)[:90] for l in text.splitlines() if "[ERROR]" in l})
    sel = re.findall(r"cluster LOD \((camera|shadow)[^)]*\) (\d+) instances, (\d+) triangles selected", text)
    last = {k: (n, t) for k, n, t in sel}   # the last line of each kind: instances, triangles
    print(f"{label}: rc={r.returncode} picture={'yes' if ppm.exists() else 'NO'} validation={val} errors={len(errs)} "
          f"cluster-select(last)={last or 'none'} {errs[:2] if errs else ''}", flush=True)


if __name__ == "__main__":
    main()
