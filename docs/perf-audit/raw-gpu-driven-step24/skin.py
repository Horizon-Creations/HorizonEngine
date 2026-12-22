"""Step 24 skinned witness: the clu.py recipe (docs/perf-audit/raw-gpu-driven-step24/clu.py) with its own output dir.

  python skin.py <label> <rhi> [K=V ...]     (HE_DUMP_SKINTEST=0.5 HE_DUMP_SKINDENSE=192 HE_CLUSTER_LOD=1 HE_GPU_CULL=1 ...)
Prints rc, picture, validation count, errors, and the skinned / camera cluster-select lines; img/<label>.dump.bmp, raw/<label>.log.
"""
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(r"F:\hw384q\out")
REPO = Path(r"C:\ProgramData\Hive\w\b-42a8ca-claude-project-thread-m36wtj")
ED = os.environ.get("HE_AB_EDITOR", r"F:\hw384t\deploy\Editor\HorizonEditor.exe")


def main():
    label, rhi, extra = sys.argv[1], sys.argv[2], sys.argv[3:]
    (HERE / "img").mkdir(parents=True, exist_ok=True)
    (HERE / "raw").mkdir(parents=True, exist_ok=True)
    ppm = HERE / "img" / f"{label}.ppm"
    ppm.unlink(missing_ok=True)
    gpu_debug = [] if os.environ.get("HE_AB_NODEBUG") == "1" else ["HE_GPU_DEBUG=1"]
    env = ["HE_HIDDEN_WINDOW=1", "HE_BACKGROUND_FPS=0", "HE_SKY_TIME=30"] + gpu_debug + ["HE_CLUSTER_STATS=1",
           f"HE_DUMP_PATH={HERE / 'img' / (label + '.dump.bmp')}", "HE_DUMP_QUIT=0", "HE_DUMP_AA=0",
           "HE_CAPTURE_FRAME=450", f"HE_CAPTURE_PATH={ppm}"] + extra
    cmd = [sys.executable, str(REPO / "scripts" / "he_perf_capture.py"), "--label", label,
           "--out", str(HERE / "raw"), "--rhi", rhi, "--warmup", "460", "--frames", "4",
           "--editor", ED, "--cfgdir", r"F:\hw384x\cfg", "--timeout", "600", "--no-counters"]
    if os.environ.get("HE_AB_SCENE") != "none":   # none: an empty editor world, the dump's own cube row and column
        cmd += ["--project", r"F:\hw384x\proj\Test\Test.heproj", "--scene", r"F:\hw384x\scenes\b.hescene"]
    for e in env:
        cmd += ["--env", e]
    r = subprocess.run(cmd, capture_output=True, text=True)
    log = HERE / "raw" / f"{label}.log"
    text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    val = len(re.findall(r"Vulkan validation:|D3D12 debug layer:|OpenGL debug \[", text))
    errs = sorted({re.sub(r"^\[[^]]*\] ", "", l)[:90] for l in text.splitlines() if "[ERROR]" in l})
    sel = re.findall(r"cluster LOD \((camera|shadow|skinned)[^)]*\) (\d+) instances, (\d+) triangles selected", text)
    last = {k: (n, t) for k, n, t in sel}
    print(f"{label}: rc={r.returncode} picture={'yes' if ppm.exists() else 'NO'} validation={val} errors={len(errs)} "
          f"cluster-select(last)={last or 'none'} {errs[:2] if errs else ''}", flush=True)


if __name__ == "__main__":
    main()
