"""mess.py <plan> [minutes]: measures the runs of plans/<plan>.txt (one wit.py command line each, in order) whenever no game and no Blender runs.
A run a Blender or a game started into is thrown away and done again. Holds F:/hwcat/tmp/PAUSE while it waits or measures; done lines go to plans/<plan>.done."""
import os, re, subprocess, sys, threading, time
from pathlib import Path
X = Path("F:/hw384x"); P = Path("F:/hwcat/tmp/PAUSE")
plan = X / "plans" / f"{sys.argv[1]}.txt"; done = plan.with_suffix(".done")
end = time.time() + 60 * float(sys.argv[2] if len(sys.argv) > 2 else 10)
GAMES = ("valorant-win64", "catania.exe", "sturmwerft", "starwarsbattlefrontii")
def busy(gate=True):
    if gate and (X / "LOCK").exists(): return "lock"
    t =subprocess.run(["tasklist", "/fo", "csv", "/nh"], capture_output=True, text=True, errors="replace").stdout.lower()
    return ("game" if any(g in t for g in GAMES) else "") or next((n for n in ('blender', 'ninja', 'cl', 'he_tests') if f'"{n}.exe"' in t), "")
def left():
    ok = set(done.read_text().splitlines()) if done.exists() else set()
    return [l for l in plan.read_text().splitlines() if l.strip() and l not in ok]
off = 0.0
try:
    while time.time() < end and (todo := left()):
        b = busy()
        if b == "game": P.unlink(missing_ok=True); time.sleep(20); continue
        # bl.sh waits 90 s at most for PAUSE: held in turns, so that what starts in a turn still waits when the running ones end.
        now = time.time()
        if now > off: off = now + 125
        if off - now > 40: P.touch()
        else: P.unlink(missing_ok=True)
        if b: time.sleep(1); continue
        (X / "RUN").touch()
        if (X / "LOCK").exists(): (X / "RUN").unlink(); continue   # taken in between
        dirty = []
        stop =threading.Event()
        def watch():
            while not stop.wait(1.0):
                if (x := busy(False)): dirty.append(x)   # a LOCK is no load: lock.sh waits for RUN to go
        w = threading.Thread(target=watch); w.start()
        r = subprocess.run([sys.executable, str(X / "wit.py")] + todo[0].split(), capture_output=True, text=True, errors="replace", env=os.environ | {"PYTHONIOENCODING": "utf-8", "WIT_NEU": "F:/hw384m/Editor/HorizonEditor.exe"})
        stop.set(); w.join(); (X / "RUN").unlink(missing_ok=True)
        o = (r.stdout + r.stderr).strip()[:330]
        if dirty or r.returncode: print("AGAIN", dirty[:1], r.returncode, o[-200:] if r.returncode else "", flush=True); continue
        with done.open("a") as f: f.write(todo[0] + "\n")
        print(o, flush=True)
finally:
    P.unlink(missing_ok=True); (X / "RUN").unlink(missing_ok=True)
print("left", len(left()), flush=True)
