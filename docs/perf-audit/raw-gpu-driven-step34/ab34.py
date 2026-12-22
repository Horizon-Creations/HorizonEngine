"""Step 34 (topic 384): foliage GPU path A/B on D3D12, one editor run per call (step 25's ab25.py, own output folder).

  python ab34.py <rhi> <scene a|b|d> <case still|fly|spin> <cache 0|1> <rep> [--perf] [--env K=V ...] [--set K=V ...] [--tag T]

One run = one fresh editor start through scripts/he_perf_capture.py (private config, hidden window, vsync off).
`still`: the camera stays where --cam pinned it. `fly` / `spin`: HE_PERF_CAM_FLY / _SPIN scripted motion; with
--stop the motion ends after STOP updates and the run records a picture at frame CAP (the image A/B of the step-15
recipe: the same pose reached by the same path, compared between runs); without --stop the run measures the motion.
The result row (validation lines, picture path) goes to results.csv next to this file.
"""
import argparse
import csv
import os
import re
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
OUT = Path(__file__).resolve().parent
ED = os.environ.get("HE_AB_EDITOR", r"F:\hw384t\deploy\Editor\HorizonEditor.exe")
PROJ = r"F:\hw384x\proj\Test\Test.heproj"
SCENES = {"a": ("a.hescene", 1024), "b": ("b.hescene", 3000), "d": ("d.hescene", 100000)}
CAM = "0,25,90,0,-0.25"
SPEED = {"fly": ("HE_PERF_CAM_FLY", "0.08"), "spin": ("HE_PERF_CAM_SPIN", "0.004")}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rhi")
    ap.add_argument("scene")
    ap.add_argument("case", choices=["still", "fly", "spin"])
    ap.add_argument("cache", choices=["0", "1"])
    ap.add_argument("rep")
    ap.add_argument("--perf", action="store_true", help="measure frames (no stop, 300 frames) instead of a picture")
    ap.add_argument("--stop", default="200", help="HE_PERF_CAM_STOP for the picture run of fly/spin")
    ap.add_argument("--cap", type=int, default=450, help="HE_CAPTURE_FRAME of the picture run")
    ap.add_argument("--warmup", type=int, default=0)
    ap.add_argument("--frames", type=int, default=0)
    ap.add_argument("--tag", default="")
    ap.add_argument("--env", action="append", default=[])
    ap.add_argument("--set", action="append", default=[], help="CustomConfig KEY=VALUE (e.g. AntiAliasing=0)")
    a = ap.parse_args()

    scene_file, total = SCENES[a.scene]
    label = f"{a.rhi}-{a.scene}-{a.case}-c{a.cache}{a.tag}-{'perf' if a.perf else 'img'}-r{a.rep}"
    # The validation / debug layer is on for the picture runs only: it multiplies the time of every pass (D3D12 scene d: 4x).
    env = ["HE_HIDDEN_WINDOW=1", "HE_BACKGROUND_FPS=0", "HE_SKY_TIME=30", f"HE_SHADOW_CACHE={a.cache}"] + a.env
    if not a.perf:
        env.append("HE_GPU_DEBUG=1")
    if a.case != "still":
        k, v = SPEED[a.case]
        env.append(f"{k}={v}")
        if not a.perf:
            env.append(f"HE_PERF_CAM_STOP={a.stop}")
    ppm = OUT / "img" / f"{label}.ppm"
    ppm.parent.mkdir(exist_ok=True)
    if a.perf:
        warmup, frames = a.warmup or 400, a.frames or 300
    else:
        warmup, frames = a.warmup or a.cap + 10, a.frames or 4
        env += [f"HE_CAPTURE_FRAME={a.cap}", f"HE_CAPTURE_PATH={ppm}"]
    ev = Path(PROJ).parent / "Saved" / "EditorView.json"
    cmd = [sys.executable, str(REPO / "scripts" / "he_perf_capture.py"), "--project", PROJ, "--label", label,
           "--out", str(OUT / "raw"), "--rhi", a.rhi, "--scene", rf"F:\hw384x\scenes\{scene_file}", "--cam", CAM,
           "--warmup", str(warmup), "--frames", str(frames), "--no-counters", "--editor", ED,
           "--cfgdir", r"F:\hw384x\cfg", "--timeout", "900"]
    for e in env:
        cmd += ["--env", e]
    for kv in a.set:
        cmd += ["--set", kv]
    if ev.exists():
        ev.unlink()   # the editor rewrites its camera every run
    t = time.time()
    r = subprocess.run(cmd, capture_output=True, text=True)
    log = OUT / "raw" / f"{label}.log"
    text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    val = len(re.findall(r"Vulkan validation:|D3D12 debug layer:|OpenGL debug \[", text))
    errs = len(re.findall(r"\[ERROR\]|\bError\b.*Vulkan|D3D12 .*ERROR", text))
    row = {"label": label, "rhi": a.rhi, "scene": a.scene, "case": a.case, "cache": a.cache, "rep": a.rep,
           "perf": int(a.perf), "validation_lines": val, "error_lines": errs, "rc": r.returncode,
           "seconds": round(time.time() - t), "picture": ppm.name if ppm.exists() else "",
           "out": (r.stdout or "").strip()[-200:]}
    p = OUT / "results.csv"
    rows = list(csv.DictReader(open(p, newline=""))) if p.exists() else []
    rows = [x for x in rows if x["label"] != label] + [row]
    cols = list(dict.fromkeys(k for x in rows for k in x))
    with open(p, "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=cols)
        w.writeheader()
        w.writerows(rows)
    print(label, "validation", val, "rc", r.returncode, row["picture"], row["out"], r.stderr.strip()[-200:], flush=True)


if __name__ == "__main__":
    main()
