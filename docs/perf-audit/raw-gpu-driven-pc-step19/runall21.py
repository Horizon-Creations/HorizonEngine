# Step 21: interleaved reps (rep > scene > backend), --expect-total on a/b/d, scene c = cell game dir camera trip.
import subprocess, sys, shutil, time
from pathlib import Path
REPO = r"C:\ProgramData\Hive\w\b-42a8ca-claude-project-thread-m36wtj"
ED = r"F:\hw384t\deploy\Editor\HorizonEditor.exe"
GAME = r"F:\hw384x\c\game\HorizonGame.exe"
PROJ = r"F:\hw384x\proj\Test\Test.heproj"
OUT = r"F:\hw384x\raw21"
SC = {"a": ("a.hescene", 600, 300, 1024), "b": ("b.hescene", 600, 300, 3000), "d": ("d.hescene", 1500, 100, 100000), "c": (None, 60, 2400, None)}
RHIS = ["D3D12", "D3D11", "Vulkan", "OpenGL"]
reps = [int(x) for x in sys.argv[1].split(",")]
scenes = sys.argv[2].split(",") if len(sys.argv) > 2 else list("abcd")
rhis = sys.argv[3].split(",") if len(sys.argv) > 3 else RHIS
for rep in reps:
    for s in scenes:
        f, wu, fr, tot = SC[s]
        for rhi in rhis:
            label = f"{rhi}-{s}-r{rep}"
            common = [sys.executable, REPO + r"\scripts\he_perf_capture.py", "--label", label, "--out", OUT, "--rhi", rhi,
                      "--warmup", str(wu), "--frames", str(fr), "--no-counters", "--timeout", "1200",
                      "--env", "HE_HIDDEN_WINDOW=1", "--env", "HE_BACKGROUND_FPS=0"]
            if s == "c":
                cmd = common + ["--editor", GAME, "--cfgdir", r"F:\hw384x\cfg21c", "--set", f"GameBackend={rhi}",
                                "--env", "HE_GAME_CAMTRAVEL=3000", "--env", "HE_GAME_CAMTRAVEL_DT=0.0166667"]
                logsrc = Path(GAME).parent / "HorizonEngine.log"
            else:
                ev = Path(PROJ).parent / "Saved" / "EditorView.json"
                if ev.exists(): ev.unlink()
                cmd = common + ["--project", PROJ, "--scene", r"F:\hw384x\scenes" + "\\" + f, "--cam", "0,25,90,0,-0.25",
                                "--expect-total", str(tot), "--retries", "3", "--editor", ED, "--cfgdir", r"F:\hw384x\cfg21"]
                logsrc = Path(ED).parent / "HorizonEngine.log"
            t = time.time()
            r = subprocess.run(cmd, capture_output=True, text=True)
            print(label, "rc", r.returncode, f"{time.time()-t:.0f}s", (r.stdout or "")[-300:].replace("\n", " | "), (r.stderr or "")[-200:].replace("\n", " | "), flush=True)
            try: shutil.copy(logsrc, rf"{OUT}\{label}.log")
            except Exception as e: print("nolog", e, flush=True)
