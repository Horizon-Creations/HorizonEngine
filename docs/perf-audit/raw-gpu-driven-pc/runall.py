import os, subprocess, sys, shutil, time, csv
from pathlib import Path
REPO = r"C:\ProgramData\Hive\w\b-42a8ca-claude-project-thread-m36wtj"
ED = r"F:\hw384t\deploy\Editor\HorizonEditor.exe"
PROJ = r"F:\hw384x\proj\Test\Test.heproj"
OUT = r"F:\hw384x\raw"
# name: (scene file, warmup frames, captured frames, expected 'total' counter)
SC = {"a": ("a.hescene", 600, 300, 1024), "b": ("b.hescene", 600, 300, 3000), "d": ("d.hescene", 1500, 100, 100000)}
rhis = sys.argv[1].split(",")
only = sys.argv[3].split(",") if len(sys.argv) > 3 else list("abd")
reps = [int(x) for x in sys.argv[2].split(",")]
for rep in reps:
    for rhi in rhis:
        for s, (f, wu, fr, tot) in SC.items():
            if s not in only:
                continue
            ev = Path(PROJ).parent / "Saved" / "EditorView.json"
            if ev.exists():
                ev.unlink()
            label = f"{rhi}-{s}-r{rep}"
            cmd = [sys.executable, REPO + r"\scripts\he_perf_capture.py", "--project", PROJ, "--label", label,
                   "--out", OUT, "--rhi", rhi, "--scene", r"F:\hw384x\scenes" + "\\" + f,
                   "--cam", "0,25,90,0,-0.25", "--warmup", str(wu), "--frames", str(fr), "--no-counters",
                   "--editor", ED, "--cfgdir", r"F:\hw384x\cfg", "--timeout", "900",
                   "--env", "HE_HIDDEN_WINDOW=1", "--env", "HE_BACKGROUND_FPS=0"]
            for attempt in range(3):
                if ev.exists():
                    ev.unlink()
                t = time.time()
                r = subprocess.run(cmd, capture_output=True, text=True)
                rows = []
                p = Path(OUT) / "runs.csv"
                if p.exists():
                    rows = [x for x in csv.DictReader(open(p)) if x["label"] == label]
                if rows and float(rows[-1].get("total") or 0) == tot and float(rows[-1].get("visible") or 0) > 0:
                    break
                print(label, "INVALID (scene not loaded), retry", attempt, flush=True)
            print(label, "rc", r.returncode, f"{time.time()-t:.0f}s", flush=True)
            print((r.stdout or "")[-600:], (r.stderr or "")[-300:], flush=True)
            if rep == 1 and s == "b":
                shutil.copy(Path(ED).parent / "HorizonEngine.log", rf"F:\hw384x\raw\{rhi}.log")
