#!/usr/bin/env python3
"""Reproducible profiler capture of the real editor loop (Metal; --rhi for the others).

Runs the deployed editor of THIS tree with a private config dir (so nobody's
Preferences leak in), opens one project, lets it warm up, records a profiler
capture through HE_PROFILE_CAPTURE (the scripted F9, see Application::Run),
waits for the editor to leave on its own and summarises the dump.

  python3 scripts/he_perf_capture.py --project /tmp/pa1/proj/Test/Test.heproj \
      --label base-vsyncoff --out docs/perf-audit/raw [--detailed] [--vsync keep] \
      [--no-counters] [--set SSAOEnabled=false --set RenderScale=0.5] [--scene variant.hescene] [--expect-total N]

--expect-total N (Thema 384 step 19): the scene loads in wall-clock time, not in frames, so a fixed
warmup can capture a half-loaded scene. Every captured frame must then report N objects (the
profiler's 'total'); a run that does not is thrown away and repeated with twice the warmup
(--retries times), so a fast backend still measures the whole scene.

A game instead of the editor: --editor <game dir>/HorizonGame without --project (and without
--scene/--cam). The backend then goes through --set GameBackend=Vulkan; the game finds its
scene through its own project.hcfg (scripts/perf/make_cell_game_dir.py builds one).

--scene copies the given scene over the project's startup scene first (keep a
pristine copy of the original yourself). --no-counters turns Metal's per-encoder
GPU counter sampling off (HE_PROFILE_COUNTERS=0): whole-frame GPU time only, the
right setting for an FPS run, since the sampling can perturb a tile GPU. --set writes editor CustomConfig keys
(bool/int/float/str, parsed as JSON when possible). The editor camera is pinned
with --cam x,y,z,yaw,pitch so every run looks at the same picture.

Windows (Thema 182 step 5): --rhi OpenGL|Vulkan|D3D11|D3D12 writes the backend into
the private config.json ("RHI"; HE_DUMP_RHI outside a dump crashes D3D at frame 1),
the editor is HorizonEditor.exe, the resident memory comes from GetProcessMemoryInfo
instead of ps, and the run is kept off the network (HE_COLLAB_OFFLINE,
HE_NET_LOOPBACK_ONLY: no firewall prompt for a new exe path).
"""
import argparse
import csv
import json
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
WINDOWS = sys.platform == "win32"
EDITOR = REPO / "out" / "deploy" / "Editor" / ("HorizonEditor.exe" if WINDOWS else "HorizonEditor")
# HE::RendererBackend (Types/Enums.h)
RHI = {"OpenGL": 0, "Vulkan": 1, "D3D11": 2, "D3D12": 3, "Metal": 4}


def rss_kb_of(pid: int):
    """Resident memory of a running process in KiB, or None."""
    if not WINDOWS:
        r = subprocess.run(["ps", "-o", "rss=", "-p", str(pid)], capture_output=True, text=True)
        return int(r.stdout.strip()) if r.stdout.strip() else None
    import ctypes
    from ctypes import wintypes

    class PMC(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD),
                    ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
                    ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
                    ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                    ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t)]
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.OpenProcess.restype = wintypes.HANDLE
    h = k32.OpenProcess(0x1000 | 0x0010, False, pid)   # QUERY_LIMITED_INFORMATION | VM_READ
    if not h:
        return None
    try:
        pmc = PMC()
        pmc.cb = ctypes.sizeof(PMC)
        ok = ctypes.WinDLL("psapi").GetProcessMemoryInfo(wintypes.HANDLE(h), ctypes.byref(pmc), pmc.cb)
        return pmc.WorkingSetSize // 1024 if ok else None
    finally:
        k32.CloseHandle(wintypes.HANDLE(h))


def parse_val(s):
    try:
        return json.loads(s)
    except json.JSONDecodeError:
        return s


def write_config(cfg_dir: Path, project, sets, cam, rhi="Metal"):
    cfg_dir.mkdir(parents=True, exist_ok=True)
    custom = {}
    if cam:
        x, y, z, yaw, pitch = (float(v) for v in cam.split(","))
        custom.update({"EditorCamValid": True, "EditorCamPosX": x, "EditorCamPosY": y,
                       "EditorCamPosZ": z, "EditorCamYaw": yaw, "EditorCamPitch": pitch})
    for kv in sets:
        k, v = kv.split("=", 1)
        custom[k] = parse_val(v)
    cfg = {
        "CustomConfig": [{"Key": k, "Value": v} for k, v in sorted(custom.items())],
        "RHI": RHI[rhi],
    }
    if project:
        cfg.update({"KnownProjects": [str(project)], "LastProjectPath": str(project)})
    (cfg_dir / "config.json").write_text(json.dumps(cfg, indent=4), encoding="utf-8")


def pct(values, p):
    v = sorted(values)
    return v[min(len(v) - 1, int(round(p / 100.0 * (len(v) - 1))))]


def summarise(dump: Path):
    d = json.loads(dump.read_text(encoding="utf-8", errors="replace"))
    s, sess = d["summary"], d["session"]
    st = s.get("stats", {})
    frames = d.get("frames", [])
    out = {
        "session": sess,
        "fps": st.get("fps"),
        "deltaMs": st.get("deltaMs"),
        "cpuMs": st.get("cpuMs"),
        "gpuMs": st.get("gpuMs"),
        "gpuTimingModes": s.get("gpuTimingModes"),
        "gpuPassesOverlap": s.get("gpuPassesOverlap", False),
        "gpuPasses": {k: {"avg": v.get("avg"), "min": v.get("min"), "max": v.get("max")}
                      for k, v in (s.get("gpuPasses") or {}).items()},
        "topScopesBySelfTime": s.get("topScopesBySelfTime"),
        "hitchCount": s.get("hitchCount", 0),
    }
    if frames:
        f0 = frames[len(frames) // 2].get("stats", {})
        out["counters_midframe"] = f0
        gm = [f["gpuMs"] for f in frames if "gpuMs" in f]
        if gm:
            out["gpuMs_median"] = statistics.median(gm)
        # Σ(detailed passes)/gpuMs — the self-check that the detailed capture's
        # passes did not overlap (≈1.00 when they are exclusive and additive).
        ratios = []
        for f in frames:
            if f.get("gpuMode") == "detailed" and f.get("gpuMs"):
                tot = sum(p["ms"] for p in f.get("gpu", []) if not p.get("approx"))
                ratios.append(tot / f["gpuMs"])
        if ratios:
            out["detailedSumOverGpu_median"] = statistics.median(ratios)
        # Per-pass percentiles from the frames themselves (the summary only
        # carries min/avg/max), and the per-frame CPU time of each depth ≤ 1
        # scope — p50 next to the mean says whether a cost is steady or spiky.
        per_pass = {}
        for f in frames:
            for p in f.get("gpu", []):
                per_pass.setdefault(p["n"], []).append(p["ms"])
        out["gpuPassPercentiles"] = {
            k: {"min": min(v), "p10": pct(v, 10), "p50": pct(v, 50), "p90": pct(v, 90)}
            for k, v in per_pass.items()}
        per_scope = {}
        for f in frames:
            acc = {}
            for sc in f.get("cpu", []):
                acc[sc["n"]] = acc.get(sc["n"], 0.0) + sc["ms"]
            for k, v in acc.items():
                per_scope.setdefault(k, []).append(v)
        out["cpuScopePerFrame"] = {
            k: {"p10": pct(v, 10), "p50": pct(v, 50), "p90": pct(v, 90), "frames": len(v)}
            for k, v in per_scope.items()}
        # Per-frame counters as medians (meshUploadBytes as the capture's total): the
        # columns the GPU-driven baseline (Thema 384) compares before and after.
        out["countersMedian"] = {
            k: statistics.median(f.get("stats", {}).get(k, 0) for f in frames)
            for k in ("draws", "tris", "visible", "total", "vramUsedMB", "vramBudgetMB")}
        out["countersMedian"]["meshUploadBytesTotal"] = sum(
            f.get("stats", {}).get("meshUploadBytes", 0) for f in frames)
        out["countersMedian"]["instanceUploadBytesTotal"] = sum(
            f.get("stats", {}).get("instanceUploadBytes", 0) for f in frames)
    cs = s.get("cpuScopes", {})
    out["cpuScopes"] = {k: {"avg": v["avg"], "self": v["selfMs"] / max(1, len(frames)),
                            "p95": v["p95"], "count": v["count"], "depth": v["depth"]}
                        for k, v in cs.items()}
    return out


CSV_SCOPES = ("Extract::transforms", "Extract::meshes", "Extract::foliage", "Extract::lights",
              "Extract::shadowFit", "ExtractFoliage")


def append_csv(path: Path, summ):
    """One row per run (Thema 384 step 2): CPU ms per phase, GPU ms per pass, counters.
    The pass columns are the union over all rows, so a backend with other pass names
    still lines up; a header that grows rewrites the file."""
    r = summ["runner"]
    row = {"label": r["label"], "rhi": r["rhi"], "scene": Path(r["scene"]).name if r["scene"] else "",
           "fps": (summ.get("fps") or {}).get("avg"),
           "cpuMs_p50": (summ.get("cpuMs") or {}).get("p50"),
           "gpuMs_p50": (summ.get("gpuMs") or {}).get("p50"),
           "rssMB_max": (summ.get("rssMB") or {}).get("max")}
    row.update((summ.get("countersMedian") or {}))
    per_scope = summ.get("cpuScopePerFrame") or {}
    for k in CSV_SCOPES:
        row[f"cpu:{k}"] = (per_scope.get(k) or {}).get("p50")
    for k, v in sorted((summ.get("gpuPassPercentiles") or {}).items()):
        row[f"gpu:{k}"] = v.get("p50")
    rows = []
    if path.exists():
        with path.open(newline="", encoding="utf-8") as fh:
            rows = list(csv.DictReader(fh))
    rows = [x for x in rows if x.get("label") != row["label"]] + [row]
    cols = list(dict.fromkeys(k for x in rows for k in x))
    with path.open("w", newline="", encoding="utf-8") as fh:
        w = csv.DictWriter(fh, fieldnames=cols)
        w.writeheader()
        w.writerows(rows)


def run_once(editor: Path, env, dumps: Path, a):
    """One editor/game start: returns (rc, wall seconds, rss samples in KiB, the new dump)."""
    before = set(dumps.glob("profile_*.json"))
    t0 = time.time()
    proc = subprocess.Popen([str(editor)], cwd=str(editor.parent), env=env,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    # Resident memory of the process, sampled once a second while it runs (next to the renderer's own VRAM counters).
    rss_kb = []
    while True:
        try:
            rc = proc.wait(timeout=1.0)
            break
        except subprocess.TimeoutExpired:
            if time.time() - t0 > a.timeout:
                proc.kill()
                print(f"[{a.label}] TIMEOUT after {a.timeout}s", file=sys.stderr)
                sys.exit(2)
            kb = rss_kb_of(proc.pid)
            if kb:
                rss_kb.append(kb)
    wall = time.time() - t0
    new = sorted(set(dumps.glob("profile_*.json")) - before)
    if not new:
        print(f"[{a.label}] no dump written (rc={rc}, {wall:.0f}s)", file=sys.stderr)
        sys.exit(3)
    return rc, wall, rss_kb, new[-1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--project", help="the .heproj the editor opens (omit for a game executable)")
    ap.add_argument("--label", required=True)
    ap.add_argument("--out", default=str(REPO / "docs" / "perf-audit" / "raw"))
    ap.add_argument("--cfgdir", default=os.path.join(tempfile.gettempdir(), "he_perf_cfg"))
    ap.add_argument("--rhi", default="Metal", choices=sorted(RHI))
    ap.add_argument("--scene", help="scene file copied over the project's startup scene")
    ap.add_argument("--set", action="append", default=[], help="CustomConfig KEY=VALUE")
    ap.add_argument("--cam", help="x,y,z,yawRad,pitchRad editor camera")
    ap.add_argument("--warmup", type=int, default=300)
    ap.add_argument("--expect-total", type=int, help="every captured frame must count this many objects")
    ap.add_argument("--retries", type=int, default=3, help="reruns with doubled warmup when --expect-total fails")
    ap.add_argument("--frames", type=int, default=600)
    ap.add_argument("--detailed", action="store_true")
    ap.add_argument("--no-counters", action="store_true",
                    help="no per-encoder GPU counter sampling (whole-frame GPU time only)")
    ap.add_argument("--vsync", default="off", choices=["off", "keep"])
    ap.add_argument("--timeout", type=float, default=600)
    ap.add_argument("--env", action="append", default=[], help="extra KEY=VALUE env")
    ap.add_argument("--editor", default=str(EDITOR),
                    help="editor binary (default: this tree's deploy); a copied deploy "
                         "dir lets two builds be measured A/B without redeploying")
    a = ap.parse_args()
    editor = Path(a.editor).resolve()
    dumps = editor.parent / "dumps"

    project = Path(a.project).resolve() if a.project else None
    if (a.scene or a.cam) and not project:
        ap.error("--scene and --cam need --project")
    if a.scene:
        heproj = json.loads(project.read_text(encoding="utf-8", errors="replace"))
        dst = project.parent / heproj["startupScene"]
        shutil.copyfile(a.scene, dst)
    write_config(Path(a.cfgdir), project, a.set, a.cam, a.rhi)
    if a.cam:
        # The editor restores the project's own Saved/EditorView.json over the config.json view (since 2026-11-26):
        # without this, --cam was silently ignored for any project that had been opened once.
        x, y, z, yaw, pitch = (float(v) for v in a.cam.split(","))
        (project.parent / "Saved").mkdir(exist_ok=True)
        (project.parent / "Saved" / "EditorView.json").write_text(json.dumps(
            {"ortho": False, "pitch": pitch, "pivot": 8.7, "position": [x, y, z], "yaw": yaw}), encoding="utf-8")

    env = dict(os.environ)
    env.update({
        "HE_CONFIG_DIR": a.cfgdir,
        "HE_PROFILE_CAPTURE": str(a.frames),
        "HE_PROFILE_DETAILED": "1" if a.detailed else "0",
        "HE_PROFILE_COUNTERS": "0" if a.no_counters else "1",
        "HE_PROFILE_VSYNC": a.vsync,
        "HE_PROFILE_NOTE": a.label,
    })
    if WINDOWS:
        env.setdefault("HE_COLLAB_OFFLINE", "1")
        env.setdefault("HE_NET_LOOPBACK_ONLY", "1")
    for kv in a.env:
        k, v = kv.split("=", 1)
        env[k] = v

    dumps.mkdir(parents=True, exist_ok=True)
    log = editor.parent / "HorizonEngine.log"
    warmup = a.warmup
    for attempt in range(a.retries + 1):
        env["HE_PROFILE_WARMUP"] = str(warmup)
        rc, wall, rss_kb, dump = run_once(editor, env, dumps, a)
        if a.expect_total is None:
            break
        totals = [f.get("stats", {}).get("total", 0)
                  for f in json.loads(dump.read_text(encoding="utf-8", errors="replace")).get("frames", [])]
        if totals and min(totals) == max(totals) == a.expect_total:
            break
        print(f"[{a.label}] warmup {warmup}: total {min(totals, default=0)}..{max(totals, default=0)}, "
              f"expected {a.expect_total}", file=sys.stderr)
        if attempt == a.retries:
            print(f"[{a.label}] scene never complete in the capture, giving up", file=sys.stderr)
            sys.exit(4)
        warmup *= 2
    a.warmup = warmup
    outdir = Path(a.out)
    outdir.mkdir(parents=True, exist_ok=True)
    dump_dst = outdir / f"{a.label}.profile.json"
    shutil.copyfile(dump, dump_dst)
    if log.exists():
        shutil.copyfile(log, outdir / f"{a.label}.log")
    summ = summarise(dump_dst)
    if rss_kb:
        summ["rssMB"] = {"max": max(rss_kb) / 1024.0, "last": rss_kb[-1] / 1024.0,
                         "samples": len(rss_kb)}
    summ["runner"] = {"label": a.label, "rc": rc, "wallSeconds": round(wall, 1), "editor": str(editor),
                      "sets": a.set, "cam": a.cam, "scene": a.scene, "warmup": a.warmup,
                      "frames": a.frames, "detailed": a.detailed, "counters": not a.no_counters,
                      "vsync": a.vsync, "rhi": a.rhi, "env": a.env}
    (outdir / f"{a.label}.summary.json").write_text(json.dumps(summ, indent=2), encoding="utf-8")
    append_csv(outdir / "runs.csv", summ)
    fps = (summ.get("fps") or {}).get("avg")
    cpu = (summ.get("cpuMs") or {}).get("p50")
    gpu = (summ.get("gpuMs") or {}).get("p50")
    print(f"[{a.label}] rc={rc} wall={wall:.0f}s fps={fps} cpu_p50={cpu} gpu_p50={gpu} "
          f"modes={summ.get('gpuTimingModes')} size={summ['session'].get('width')}x"
          f"{summ['session'].get('height')}")


if __name__ == "__main__":
    main()
