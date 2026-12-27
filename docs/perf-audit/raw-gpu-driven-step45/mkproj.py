"""Witness project of topic 384 PC-A from COPIES of Catania's models (F:/Catania is read-only and still changing: one copy, date noted).

  python mkproj.py assets          copy meshes with their materials and textures, import the glb-only ones, no DAGs yet -> F:/hw384x/cat_src
  python mkproj.py dag <name> <build dir>   project F:/hw384x/<name>: hard links to cat_src's textures, own mesh files, DAGs from that build
  python mkproj.py scenes <name>   the scenes, into F:/hw384x/scenes (mesh ids are the same in every project)
"""
import json, os, random, re, shutil, struct, subprocess, sys, uuid
from pathlib import Path

CAT = Path("F:/Catania/Content")
SRC = Path("F:/hw384x/cat_src")
MESHES = """Baukasten/Draussen/Felder/Meshes/SM_Feld_Weizen_4x4_N Baukasten/Draussen/Felder/Meshes/SM_Feld_Weizen_4x4_b_N
Baukasten/Draussen/Felder/Meshes/SM_Feld_Gerste_4x4_N Baukasten/Gebaeude/Burg/Meshes/SM_A_Palas_N
Baukasten/Gebaeude/Kirche/Meshes/SM_A_Stadtkirche_N Baukasten/Gebaeude/Haeuser/Meshes/SM_A_Zunfthaus_N
Baukasten/Gebaeude/Haeuser/Meshes/SM_A_Reihenhaus_1_N Baukasten/Gebaeude/Haeuser/Meshes/SM_A_Reihenhaus_2_b_N
Baukasten/Gebaeude/Haeuser/Meshes/SM_A_Reihenhaus_3_c_N Baukasten/Gebaeude/Haeuser/Meshes/SM_A_Kleinhaus_e_N
Baukasten/Gebaeude/Haeuser/Meshes/SM_A_Stadthaus_N Baukasten/Draussen/Natur/Meshes/SM_Grass_A
Baukasten/Draussen/Markt/Meshes/SM_MarketStall Baukasten/Draussen/Markt/Meshes/SM_A_Platzbrunnen_N""".split()
GLB = {"SM_Birke_A_N": "F:/Catania/Source/glb/Village", "SM_Eiche_alt_N": "F:/Catania/Source/glb/Village", "SM_Gras_hoch_4x4_N": "F:/Catania/Source/glb/Village",
       "SM_Heudieme_gross_N": "F:/Catania/Source/glb/Village", "SM_Heuhaufen_spitz_N": "F:/Catania/Source/glb/Village", "SM_Tree_Old_A": "F:/MedievalVillage/Source/glb/Village"}
BUILD = Path("F:/hw384base")


def meta(p):
    d = open(p, "rb").read(4096)
    o = d.index(b"META") + 14
    return d[o:o + 16]


def refs(data, ids, paths):
    out = set()
    for m in re.finditer(rb"[A-Za-z0-9_/ .\-]{4,200}\.hasset", data):
        s = m.group().decode()
        for k in (s, s.split("Content/")[-1]):
            if k in paths: out.add(k)
    # ids stand at any alignment: look at every known one
    for i, p in ids.items():
        if i in data: out.add(p)
    return out


def assets():
    if (SRC / "DATE.txt").exists(): sys.exit("cat_src exists already: one copy, on purpose")
    lib = [p for d in ("Baukasten/Materialien", "Baukasten/Texturen") for p in (CAT / d).rglob("*.hasset")]
    paths = {p.relative_to(CAT).as_posix() for p in lib}
    ids = {meta(p): p.relative_to(CAT).as_posix() for p in lib}
    todo, seen = [m + ".hasset" for m in MESHES], set()
    while todo:
        r = todo.pop()
        if r in seen: continue
        seen.add(r)
        (SRC / r).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(CAT / r, SRC / r)
        d = open(CAT / r, "rb").read() if "/Texturen/" not in r else b""
        todo += refs(d[:200000] + d[-200000:] if len(d) > 4000000 else d, ids, paths) - {r}
    glb = SRC.parent / "cat_glb" / "Neu"
    glb.mkdir(parents=True, exist_ok=True)
    for n, d in GLB.items(): shutil.copyfile(f"{d}/{n}.glb", glb / f"{n}.glb")
    env = dict(os.environ, PATH=str(BUILD / "deploy/Editor") + ";" + os.environ["PATH"])
    r = subprocess.run([str(BUILD / "src/HE_Tools/asset_compiler.exe"), str(glb.parent), str(SRC)], env=env, capture_output=True, text=True)
    print(r.stdout[-300:], r.stderr[-300:])
    # The import writes empty materials beside the meshes: give them the real ones' content under their own id.
    for m in (SRC / "Neu").rglob("M_*.hasset"):
        real = CAT / "Baukasten/Materialien" / m.name
        if not real.exists(): print("no real material:", m.name); continue
        own, d = meta(m), open(real, "rb").read()
        open(m, "wb").write(d.replace(meta(real), own))
        for t in refs(d, ids, paths):
            if "/Texturen/" in t and not (SRC / t).exists(): shutil.copyfile(CAT / t, SRC / t)
    import datetime
    (SRC / "DATE.txt").write_text(datetime.datetime.now().isoformat())
    print(len(seen), "assets,", sum(f.stat().st_size for f in SRC.rglob("*.hasset")) // 10**6, "MB")


def project(name, build):
    root = Path("F:/hw384x") / name
    for p in SRC.rglob("*.hasset"):
        q = root / "Content" / p.relative_to(SRC)
        q.parent.mkdir(parents=True, exist_ok=True)
        if q.exists(): q.unlink()
        if p.name.startswith("SM_"): shutil.copyfile(p, q)
        else: os.link(p, q)
    (root / "Content/Scenes").mkdir(exist_ok=True)
    (root / f"{name}.heproj").write_text(json.dumps({"id": uuid.uuid5(uuid.NAMESPACE_URL, "hw384x").hex, "name": name, "version": "0.1", "scriptLanguage": "Lua", "startupScene": "Content/Scenes/Main.hescene"}))
    env = dict(os.environ, PATH=str(Path(build) / "deploy/Editor") + ";" + os.environ["PATH"])
    ms = [p.relative_to(root / "Content").as_posix() for p in (root / "Content").rglob("SM_*.hasset")]
    before = {m: (root / "Content" / m).stat().st_size for m in ms}
    import time
    from concurrent.futures import ThreadPoolExecutor
    def one(m):
        t = time.time()
        r = subprocess.run([str(Path(build) / "src/HE_Tools/asset_compiler.exe"), "--clusters", str(root / "Content"), m], env=env, capture_output=True, text=True, creationflags=0x40)
        return m, time.time() - t, r.returncode, r.stderr[-200:]
    with ThreadPoolExecutor(6) as ex:
        for m, s, rc, err in ex.map(one, ms):
            print(f"{Path(m).stem:28s} {before[m] / 1e6:7.1f} -> {(root / 'Content' / m).stat().st_size / 1e6:7.1f} MB  {s:5.1f} s rc {rc} {err.strip()}")


if __name__ == "__main__":
    {"assets": assets, "dag": project}[sys.argv[1]](*sys.argv[2:])
