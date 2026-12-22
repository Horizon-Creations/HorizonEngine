"""Pixel A/B for step 3 on the PC: before = 06f6be699 deploy (twice: b1, b2 = control), after = tip.
usage: ab.py <rhi> <set: main|up> """
import os, subprocess, sys, json, shutil
from pathlib import Path
import numpy as np
from PIL import Image

REPO = Path(r"C:\ProgramData\Hive\w\b-42a8ca-claude-project-thread-m36wtj")
OLD = r"F:\hw384ob\deploy\Editor\HorizonEditor.exe"
NEW = r"F:\hw384t\deploy\Editor\HorizonEditor.exe"
OUT = Path(r"F:\hw384x\ab")
PIN = "TOD=0.5 DAYNIGHT=0 COVERAGE=0 CLOUDMODE=0 STARDENS=0 NEBULA=0 MILKYWAY=0 AURORA=0".split()
MAIN = {
    "section_p0": "SECTIONTEST=1 PITCH=0", "decal": "DECALTEST=1", "ssr": "SSRTEST=1 SSR=1",
    "girefl": "GIREFLTEST=1", "fog": "FOGTEST=1", "water": "WATERTEST=1",
    "water_h": "WATERTEST=1 PITCH=-1 CAMY=2", "ortho": "SECTIONTEST=1 ORTHO=1",
    "motionblur": "SECTIONTEST=1 MOTIONBLUR=1 MBYAWSTEP=2", "taa": "SECTIONTEST=1 AA=3 FRAMES=8",
    "skin": "SKINTEST=1", "tileworld": "TILEWORLD=1", "preview": "PREVIEW=1",
}
FIX = {
    "decal_def": "DECALTEST=1 RENDERPATH=1 CAMY=5 CAMZ=2 PITCH=-30",
    "decal_fwd": "DECALTEST=1 RENDERPATH=0 CAMY=5 CAMZ=2 PITCH=-30",
    "water": "WATERTEST=1 CAMY=3.5 CAMZ=6 PITCH=-25",
    "water_h": "WATERTEST=1 PITCH=-1 CAMY=2",
    "skin": "SHADOWINSTTEST=1 SKINTEST=4 RENDERPATH=0 CAMY=5 PITCH=-18 FRAMES=8",
    "tileworld": "TILEWORLDGEN=8,300,20 TILEWORLD=F:/hw384x/tw.pack,1 CAMX=2000 CAMY=400 CAMZ=2000 PITCH=-25 FRAMES=60",
    "preview": "MATERIALTEST=matte PREVIEW=1 CAMY=3.5 CAMZ=6 PITCH=-12",
}
UP = {}
for aa, n in ((5, "fsr"), (6, "dlss"), (7, "xess")):
    for rs in ("1", "0.67"):
        UP[f"{n}_rs{rs}"] = f"SECTIONTEST=1 FRAMES=8 AA={aa} RENDERSCALE={rs}"


def shot(editor, name, tag, rhi, kv):
    d = OUT / rhi
    d.mkdir(parents=True, exist_ok=True)
    png = d / f"{name}.{tag}.png"
    env = dict(os.environ, HE_SHOT_EDITOR=editor, HE_HIDDEN_WINDOW="1", HE_BACKGROUND_FPS="0",
               HE_COLLAB_OFFLINE="1", HE_SKY_TIME="30", HE_NET_LOOPBACK_ONLY="1", HE_CONFIG_DIR=str(OUT / "cfg" / f"{rhi}{tag}"))
    for k in list(env):
        if k.startswith("HE_DUMP_"):
            del env[k]
    shutil.rmtree(env["HE_CONFIG_DIR"], ignore_errors=True)
    Path(env["HE_CONFIG_DIR"]).mkdir(parents=True, exist_ok=True)
    cmd = [sys.executable, str(REPO / "scripts" / "he_shot.py"), str(png), f"RHI={rhi}"] + PIN + kv.split()
    r = subprocess.run(cmd, env=env, capture_output=True, text=True)
    return png if png.exists() else None


def diff(a, b):
    x = np.asarray(Image.open(a).convert("RGB"), dtype=np.int16)
    y = np.asarray(Image.open(b).convert("RGB"), dtype=np.int16)
    if x.shape != y.shape:
        return None
    m = np.abs(x - y).max(axis=2)
    return int((m > 2).sum()), int(m.max())


rhi, which = sys.argv[1], sys.argv[2]
cfgs = {"main": MAIN, "up": UP, "fix": FIX}[which]
rows = []
for name, kv in cfgs.items():
    p = {t: shot(ed, name, t, rhi, kv) for t, ed in (("b1", OLD), ("a", NEW), ("b2", OLD))}
    if all(p.values()):
        c, a = diff(p["b1"], p["b2"]), diff(p["b1"], p["a"])
    else:
        c = a = None
    rows.append({"name": name, "kv": kv, "control": c, "after": a, "missing": [t for t, v in p.items() if not v]})
    print(rhi, name, "control(b1-b2)", c, "after(b1-a)", a, rows[-1]["missing"], flush=True)
(OUT / f"{rhi}-{which}.json").write_text(json.dumps(rows, indent=1))
