"""Step 27 (topic 384): OpenGL 4.3 GPU culling + multi-draw indirect witnesses, one editor run per call.

  python run27.py <scene a|b|d> <label> [--editor EXE] [--cap N] [--warmup W --frames F] [--env K=V ...]

One run = one fresh editor start through scripts/he_perf_capture.py (private config, hidden window, vsync off), the scenes of
step 20 (F:\\hw384x, a = 1024, b = 3000, d = 100000 objects, still camera). `--cap N`: a picture at frame N (HE_CAPTURE_FRAME;
img/<label>.ppm). The row goes to results27.csv next to this file: log counts (GPU cull verify lines / mismatches, errors, GL
debug messages of MEDIUM or HIGH severity with HE_GL_DEBUG=1), CPU work (cpuMs p50 - WaitFrame p50: WaitFrame sits inside
Render), the shadow pass's CPU scope, the new scopes, VRAM.
"""
import argparse
import csv
import json
import re
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
OUT = Path(__file__).resolve().parent
ED = r"F:\hw384t\new27\Editor\HorizonEditor.exe"
PROJ = r"F:\hw384x\proj\Test\Test.heproj"
SCENES = {"a": "a.hescene", "b": "b.hescene", "d": "d.hescene"}
CAM = "0,25,90,0,-0.25"


def p50(d, *path):
    for k in path:
        d = (d or {}).get(k)
    return d


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("scene")
    ap.add_argument("label")
    ap.add_argument("--rhi", default="OpenGL")
    ap.add_argument("--editor", default=ED)
    ap.add_argument("--cap", type=int, default=0)
    ap.add_argument("--warmup", type=int, default=600)
    ap.add_argument("--frames", type=int, default=300)
    ap.add_argument("--env", action="append", default=[])
    a = ap.parse_args()

    env = ["HE_HIDDEN_WINDOW=1", "HE_BACKGROUND_FPS=0", "HE_SKY_TIME=30"] + a.env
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
    row = {"label": a.label, "scene": a.scene, "rc": r.returncode, "seconds": round(time.time() - t),
           "cull_lines": len(re.findall(r"GPU cull frame \d+", text)),
           "cull_mismatch": len(re.findall(r"GPU cull frame .*MISMATCH", text)),
           "inst_lines": len(re.findall(r"GPU Instances table frame", text)),
           "inst_mismatch": len(re.findall(r"GPU Instances table frame .*MISMATCH", text)),
           "scene_tables_differ": len(re.findall(r"GPU scene tables differ", text)),
           "cull_pipeline_failed": len(re.findall(r"GPU cull pipeline failed", text)),
           "camera_gpu": len(re.findall(r"the camera culls \d+ of \d+ static meshes on the GPU", text)),
           "count_draw": len(re.findall(r"shadow views draw with glMultiDrawElementsIndirectCount", text)),
           "gl_debug_medium_high": len(re.findall(r"OpenGL debug \[(?:MEDIUM|HIGH)\]", text)),
           "error_lines": len(re.findall(r"\[ERROR\]", text)),
           "picture": ppm.name if ppm.exists() else ""}
    sm = OUT / "raw" / f"{a.label}.summary.json"
    prof = OUT / "raw" / f"{a.label}.profile.json"
    if prof.exists():
        prof.unlink()   # 100+ MB each; the summary stays
    if sm.exists():
        s = json.load(open(sm))
        sc = s.get("cpuScopePerFrame", {})
        gp = s.get("gpuPasses", {})
        cpu, wait = p50(s, "cpuMs", "p50"), p50(sc, "WaitFrame", "p50")
        row.update(gpu_p50=p50(s, "gpuMs", "p50"), cpu_p50=cpu, wait_p50=wait,
                   cpu_work_p50=round(cpu - (wait or 0.0), 4) if cpu is not None else None,
                   fps=p50(s, "fps", "avg"), render_p50=p50(sc, "Render", "p50"), shadow_cpu_p50=p50(sc, "Shadow", "p50"),
                   shadow_gpu_avg=p50(gp, "Shadow", "avg"), scene_gpu_avg=p50(gp, "Scene", "avg"),
                   shadow_gpu_cull_p50=p50(sc, "GL::ShadowGpuCull", "p50"), camera_gpu_cull_p50=p50(sc, "GL::CameraGpuCull", "p50"),
                   cull_dispatch_p50=p50(sc, "GL::CullDispatch", "p50"),
                   cull_buckets_p50=p50(sc, "GL::CullBuckets", "p50"), gpu_scene_p50=p50(sc, "GL::GpuScene", "p50"),
                   vram_mb=p50(s, "countersMedian", "vramUsedMB"))
    p = OUT / "results27.csv"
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
