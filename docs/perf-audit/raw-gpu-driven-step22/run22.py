"""Step 22 (topic 384): D3D12 GPU scene + geometry pool witnesses, one editor run per call.

  python run22.py <rhi> <scene a|b|d> <label> [--editor EXE] [--debug] [--cap N] [--warmup W --frames F] [--env K=V ...]

One run = one fresh editor start through scripts/he_perf_capture.py (private config, hidden window, vsync off), the scenes of
step 20 (F:\\hw384x, a = 1024, b = 3000, d = 100000 objects, still camera). `--debug`: the D3D12 debug layer on (HE_GPU_DEBUG=1;
never for timing). `--cap N`: a picture at frame N (HE_CAPTURE_FRAME; img/<label>.ppm). The row (log counts, instance upload
bytes of the measured window, mesh upload bytes) goes to results22.csv next to this file.
"""
import argparse
import csv
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
OUT = Path(__file__).resolve().parent
ED = r"F:\hw384t\deploy\Editor\HorizonEditor.exe"
PROJ = r"F:\hw384x\proj\Test\Test.heproj"
SCENES = {"a": "a.hescene", "b": "b.hescene", "d": "d.hescene"}
CAM = "0,25,90,0,-0.25"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rhi")
    ap.add_argument("scene")
    ap.add_argument("label")
    ap.add_argument("--editor", default=ED)
    ap.add_argument("--debug", action="store_true")
    ap.add_argument("--cap", type=int, default=0)
    ap.add_argument("--warmup", type=int, default=600)
    ap.add_argument("--frames", type=int, default=300)
    ap.add_argument("--env", action="append", default=[])
    a = ap.parse_args()

    env = ["HE_HIDDEN_WINDOW=1", "HE_BACKGROUND_FPS=0", "HE_SKY_TIME=30"] + a.env
    if a.debug:
        env.append("HE_GPU_DEBUG=1")
    warmup, frames = a.warmup, a.frames
    ppm = OUT / "img" / f"{a.label}.ppm"
    if a.cap:
        ppm.parent.mkdir(exist_ok=True)
        env += [f"HE_CAPTURE_FRAME={a.cap}", f"HE_CAPTURE_PATH={ppm}"]
        warmup, frames = a.cap + 10, 4
    ev = Path(PROJ).parent / "Saved" / "EditorView.json"
    cmd = [sys.executable, str(REPO / "scripts" / "he_perf_capture.py"), "--project", PROJ, "--label", a.label,
           "--out", str(OUT / "raw"), "--rhi", a.rhi, "--scene", rf"F:\hw384x\scenes\{SCENES[a.scene]}", "--cam", CAM,
           "--warmup", str(warmup), "--frames", str(frames), "--no-counters", "--editor", a.editor,
           "--cfgdir", r"F:\hw384x\cfg", "--timeout", "900"]
    for e in env:
        cmd += ["--env", e]
    if ev.exists():
        ev.unlink()   # the editor rewrites its camera every run
    t = time.time()
    r = subprocess.run(cmd, capture_output=True, text=True)
    log = OUT / "raw" / f"{a.label}.log"
    text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    row = {"label": a.label, "rhi": a.rhi, "scene": a.scene, "rc": r.returncode, "seconds": round(time.time() - t),
           "debug_layer_warn": len(re.findall(r"\[ WARN\].*D3D12 debug layer:", text)),
           "debug_layer_errors": len(re.findall(r"\[ERROR\].*D3D12 debug layer:", text)),
           "verify_lines": len(re.findall(r"differ from a fresh build|GPU mesh table differs|GpuScene verify|Extract verify: (?:object|\d+ mesh objects)", text)),
           "verify_rebuilds": len(re.findall(r"Extract verify: full rebuild", text)),
           "last_rebuild_frame": max([int(m) for m in re.findall(r"\[f\s*(\d+)\] Extract verify: full rebuild", text)] or [-1]),
           "error_lines": len(re.findall(r"\[ERROR\]", text)),
           "pool_grows": len(re.findall(r"geometry pool", text)),
           "picture": ppm.name if ppm.exists() else ""}
    prof = OUT / "raw" / f"{a.label}.profile.json"
    if prof.exists():
        fr = json.load(open(prof)).get("frames", [])
        up = [f.get("stats", {}).get("instanceUploadBytes", 0) for f in fr]
        nz = [i for i, u in enumerate(up) if u]
        row.update(frames=len(fr), instance_upload_bytes=sum(up), upload_frames=len(nz), last_upload_frame=nz[-1] if nz else -1,
                   mesh_upload_bytes=sum(f.get("stats", {}).get("meshUploadBytes", 0) for f in fr))
        prof.unlink()   # 100+ MB each; the summary stays
    sm = OUT / "raw" / f"{a.label}.summary.json"
    if sm.exists():
        s = json.load(open(sm))
        sc = s.get("cpuScopePerFrame", {}).get("D3D12::GpuScene", {})
        row.update(gpu_p50=(s.get("gpuMs") or {}).get("p50"), cpu_p50=(s.get("cpuMs") or {}).get("p50"),
                   fps=(s.get("fps") or {}).get("avg"), gpuscene_p50_ms=sc.get("p50"), gpuscene_frames=sc.get("frames"),
                   vram_mb=(s.get("countersMedian") or {}).get("vramUsedMB"))
    p = OUT / "results22.csv"
    rows = list(csv.DictReader(open(p, newline=""))) if p.exists() else []
    rows = [x for x in rows if x["label"] != a.label] + [row]
    cols = list(dict.fromkeys(k for x in rows for k in x))
    with open(p, "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=cols)
        w.writeheader()
        w.writerows(rows)
    print(json.dumps(row), r.stderr.strip()[-200:], flush=True)


if __name__ == "__main__":
    main()
