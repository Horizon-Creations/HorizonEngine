"""Step 20 (topic 384): one HE_DUMP_* witness frame of the deployed editor, with the validation layer on.

  python dump.py <label> <rhi> [K=V ...]        K=V: an environment variable of the run (HE_DUMP_CLUSTERTEST=6,grid ...)

Writes img/<label>.bmp, copies the log to raw/<label>.log and appends a row to dump_results.csv (validation lines, rc).
Private config dir per run, hidden window, no network (the repo's he_perf_capture does the same for its runs).
"""
import csv
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

OUT = Path(__file__).resolve().parent
ED = Path(os.environ.get("HE_AB_EDITOR", r"F:\hw384t\deploy\Editor\HorizonEditor.exe"))


def main():
    label, rhi, extra = sys.argv[1], sys.argv[2], sys.argv[3:]
    (OUT / "img").mkdir(exist_ok=True)
    (OUT / "raw").mkdir(exist_ok=True)
    bmp = OUT / "img" / f"{label}.bmp"
    bmp.unlink(missing_ok=True)
    cfg = Path(tempfile.gettempdir()) / "he_step20_dump_cfg"
    shutil.rmtree(cfg, ignore_errors=True)
    cfg.mkdir(parents=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("HE_DUMP_")}
    env.update({"HE_CONFIG_DIR": str(cfg), "HE_COLLAB_OFFLINE": "1", "HE_NET_LOOPBACK_ONLY": "1", "HE_HIDDEN_WINDOW": "1",
                "HE_BACKGROUND_FPS": "0", "HE_SKY_TIME": "30", "HE_GPU_DEBUG": "1", "HE_DUMP_PATH": str(bmp),
                "HE_DUMP_QUIT": "1", "HE_DUMP_RHI": rhi, "HE_DUMP_AA": "0", "HE_DUMP_FRAMES": "20"})
    for kv in extra:
        k, v = kv.split("=", 1)
        env[k] = v
    log = ED.parent / "HorizonEngine.log"
    log.unlink(missing_ok=True)
    t = time.time()
    p = subprocess.Popen([str(ED)], cwd=str(ED.parent), env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        rc = p.wait(timeout=180)
    except subprocess.TimeoutExpired:
        p.kill()
        rc = "timeout"
    text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    if log.exists():
        shutil.copyfile(log, OUT / "raw" / f"{label}.log")
    val = len(re.findall(r"Vulkan validation:|D3D12 debug layer:|OpenGL debug \[", text))
    errs = len(re.findall(r"\[ERROR\]", text))
    row = {"label": label, "rhi": rhi, "validation_lines": val, "error_lines": errs, "rc": rc, "seconds": round(time.time() - t),
           "picture": bmp.name if bmp.exists() else "", "env": " ".join(extra)}
    path = OUT / "dump_results.csv"
    rows = list(csv.DictReader(open(path, newline=""))) if path.exists() else []
    rows = [x for x in rows if x["label"] != label] + [row]
    cols = list(dict.fromkeys(k for x in rows for k in x))
    with open(path, "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=cols)
        w.writeheader()
        w.writerows(rows)
    print(label, "validation", val, "errors", errs, "rc", rc, row["picture"], flush=True)


if __name__ == "__main__":
    main()
