"""One witness run of topic 384 PC-A..I: python wit.py <rhi> <scene> <view> [options] [ENV=VALUE ...]

--proj kat_alt|kat_neu   the project (DAGs of the old / the new builder)      --ed base|neu   the editor build
--gpu amd|nvidia         default amd while a game of the human runs, else nvidia
--pic                    a picture at frame --cap (raw/<label>.ppm) instead of a measurement; debug layers on with --debug
--set KEY=VALUE          editor settings (GlobalIlluminationEnabled=true, AntiAliasing=0 ...)   --tag T  --rep N
Prints one line and appends it to runs.csv. Refuses to measure on the RTX while a game runs or Blender renders.
"""
import argparse, csv, json, os, re, statistics, subprocess, sys, time
from pathlib import Path

X = Path("F:/hw384x")
REPO = Path("F:/hw384")
ED = {"base": "F:/hw384base/deploy/Editor/HorizonEditor.exe", "neu": "F:/hw384b/deploy/Editor/HorizonEditor.exe"}
if os.environ.get("WIT_NEU"): ED["neu"] = os.environ["WIT_NEU"]   # mess.py: the frozen copy
sys.path.insert(0, str(X))
from mkscene import CAMS

GAMES = ("valorant-win64", "catania.exe", "sturmwerft", "starwarsbattlefrontii")


def tasks():
    return subprocess.run(["tasklist", "/fo", "csv", "/nh"], capture_output=True, text=True, errors="replace").stdout.lower()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rhi"); ap.add_argument("scene"); ap.add_argument("view")
    ap.add_argument("--proj", default="kat_alt"); ap.add_argument("--ed", default="base")
    ap.add_argument("--gpu"); ap.add_argument("--pic", action="store_true"); ap.add_argument("--debug", action="store_true")
    ap.add_argument("--cap", type=int, default=120); ap.add_argument("--warmup", type=int, default=150); ap.add_argument("--frames", type=int, default=200)
    ap.add_argument("--set", action="append", default=[]); ap.add_argument("--tag", default=""); ap.add_argument("--rep", default="1")
    ap.add_argument("--timeout", default="170")
    ap.add_argument("env", nargs="*")
    a = ap.parse_args()
    t = tasks()
    game = any(g in t for g in GAMES)
    gpu = a.gpu or ("amd" if game else "nvidia")
    if game and gpu == "nvidia": sys.exit("a game of the human is running: not on the RTX 4070")
    if not a.pic and gpu == "nvidia" and "blender.exe" in t and not os.environ.get("WIT_BLENDER_OK"):
        sys.exit("Blender is rendering: no measurement (F:/hwcat/tmp/PAUSE)")
    label = "-".join(x for x in (a.rhi, a.scene, a.view, a.proj.split("_")[1], a.ed, gpu, a.tag, "pic" if a.pic else "perf", f"r{a.rep}") if x)
    raw = X / "raw"
    raw.mkdir(exist_ok=True)
    ppm = raw / f"{label}.ppm"
    ppm.unlink(missing_ok=True)
    env = ["HE_HIDDEN_WINDOW=1", "HE_BACKGROUND_FPS=0", "HE_SKY_TIME=30", "HE_CLUSTER_STATS=1", "HE_SKIP_PROJECT_PREFLIGHT=1", "HE_CLUSTER_DERIVE=0"]
    if a.rhi == "Vulkan": env.append(f"HE_VK_DEVICE={gpu}")
    elif a.rhi != "OpenGL": env.append(f"HE_D3D_ADAPTER={gpu}")
    if a.debug: env.append("HE_GPU_DEBUG=1")
    if a.pic: env += [f"HE_CAPTURE_FRAME={a.cap}", f"HE_CAPTURE_PATH={ppm}"]
    kind = re.sub(r"\d+", "", a.scene)
    cam = CAMS[kind][a.view] if a.view in CAMS[kind] else a.view
    cmd = [sys.executable, str(REPO / "scripts/he_perf_capture.py"), "--project", str(X / a.proj / f"{a.proj}.heproj"), "--label", label, "--out", str(raw),
           "--rhi", a.rhi, "--scene", str(X / "scenes" / f"{a.scene}.hescene"), f"--cam={cam}", "--warmup", str(a.cap + 5 if a.pic else a.warmup),
           "--frames", str(4 if a.pic else a.frames), "--editor", ED[a.ed], "--cfgdir", str(X / f"cfg_{a.ed}"), "--timeout", a.timeout]
    for s in a.set: cmd += ["--set", s]
    for e in env + a.env: cmd += ["--env", e]
    t0 = time.time()
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
    log = raw / f"{label}.log"
    text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    if not text and r.returncode:   # the capture script copies the log only after a dump
        p = Path(ED[a.ed]).parent / "HorizonEngine.log"
        text = p.read_text(encoding="utf-8", errors="replace")
        log.write_text(text, encoding="utf-8")
    row = {"label": label, "rhi": a.rhi, "scene": a.scene, "view": a.view, "proj": a.proj, "ed": a.ed, "gpu": gpu, "tag": a.tag, "rep": a.rep, "pic": int(a.pic),
           "rc": r.returncode, "s": round(time.time() - t0)}
    s = raw / f"{label}.summary.json"
    prof = raw / f"{label}.profile.json"
    if s.exists() and r.returncode == 0:
        d = json.loads(s.read_text(encoding="utf-8"))
        fr = json.loads(prof.read_text(encoding="utf-8", errors="replace")).get("frames", [])
        def pc(k, p):
            v = sorted(f[k] for f in fr if f.get(k))
            return round(v[min(len(v) - 1, int(p / 100 * (len(v) - 1) + .5))], 2) if v else None
        c = d.get("countersMedian") or {}
        row |= {"dt50": pc("deltaMs", 50), "cpu50": pc("cpuMs", 50), "cpu99": pc("cpuMs", 99), "gpu50": pc("gpuMs", 50), "gpu99": pc("gpuMs", 99),
                "draws": c.get("draws"), "tris": c.get("tris"), "vramMB": round(c.get("vramUsedMB") or 0), "rssMB": round((d.get("rssMB") or {}).get("max") or 0)}
        prof.unlink()   # tens of MB each; the summary stays
    sel = re.findall(r"cluster LOD \((camera|shadow)[^)]*\) (\d+) instances, (\d+) triangles selected, (\d+) sections whole", text)
    for k in ("camera", "shadow"):
        z = [x for x in sel if x[0] == k]
        row[f"clu_{k}"] = z[-1][2] if z else ""
    row["val"] = len(re.findall(r"Vulkan validation:|D3D12 debug layer:|OpenGL debug \[", text))
    row["errors"] = len({re.sub(r"^.*?\[ERROR\]", "", l)[:90] for l in text.splitlines() if "[ERROR]" in l})
    row["ppm"] = ppm.name if ppm.exists() else ""
    row["set"] = " ".join(a.set + a.env)
    p = X / "runs.csv"
    rows = [x for x in csv.DictReader(open(p, newline=""))] if p.exists() else []
    rows = [x for x in rows if x["label"] != label] + [row]
    cols = list(dict.fromkeys(k for x in rows for k in x))
    with open(p, "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=cols); w.writeheader(); w.writerows(rows)
    print({k: v for k, v in row.items() if v not in ("", None) and k not in ("rhi", "scene", "view", "proj", "ed", "gpu", "tag", "rep")}, r.stderr.strip()[-300:] if r.returncode else "", flush=True)


if __name__ == "__main__":
    main()
