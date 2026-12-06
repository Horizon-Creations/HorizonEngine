#!/usr/bin/env python3
"""Seasons (Thema 330, step 7): the CC0 ground textures for spring, autumn and winter, downloaded and staged
under the names the season packer of step 5 reads (docs/seasons-plan-2026-12-04.md, section 4).

    python3 -I season_sets.py download <root>            # <root>/sets/<id>/<Map>.<ext> + <root>/plan.json
    python3 -I season_sets.py stage <root> <staging>      # <staging>/<Group>/<Role>_<Season>_<Map>[_v2|_v3].<ext>
    python3 -I season_sets.py preview <staging> <out.jpg> # one tile per role/season/variant (needs Pillow)

`download` needs only the standard library. Per set: Albedo, Normal (OpenGL convention), Roughness, AO, Height, 2k;
Poly Haven as jpg (Normal as png: jpg wrecks normals), ambientCG from its 2K-PNG zip. Both sources are CC0
(polyhaven.com/license, ambientcg.com/license); docs/seasons-textures-2026-12-06.md lists every set with its link.
Summer is not here: it is the group's existing arrays (decision E4), and a season a role has no entry for falls
back to summer (Mountains Rock in winter: snow on rock is the weather's job, E3). Variants follow the summer
arrays: v1, v2, v3 drawn per hex for ground roles; for Rock by slope (v1 medium, v2 large faces, v3 small stones).
"""
import concurrent.futures as cf
import io
import json
import pathlib
import shutil
import sys
import urllib.request
import zipfile

# <group> -> <role label without the space> -> <season> -> [v1, v2, v3]; "acg:" = ambientCG, else Poly Haven.
PLAN = {
 "Forest": {
  "ForestFloor": {"Spring": ["forrest_ground_01", "forest_leaves_02", "acg:Ground037"],
                  "Autumn": ["forest_leaves_04", "leaves_forest_ground", "forest_floor"],
                  "Winter": ["winter_leaves", "dry_decay_leaves", "forest_ground_06"]}},
 "Grassland": {
  "Meadow": {"Spring": ["leafy_grass", "acg:Grass004", "acg:Ground037"],
             "Autumn": ["forest_leaves_02", "withered_grass", "forest_floor"],
             "Winter": ["raked_dirt", "brown_mud_03", "winter_leaves"]}},
 "Mountains": {
  "Grass": {"Spring": ["acg:Grass004", "leafy_grass", "acg:Grass003"],
            "Autumn": ["forest_floor", "forest_leaves_02", "leaves_forest_ground"],
            "Winter": ["withered_grass", "raked_dirt", "dry_decay_leaves"]},
  "Dirt": {"Spring": ["brown_mud_02", "brown_mud_03", "forest_ground_05"],
           "Autumn": ["forest_leaves_04", "park_dirt", "leaves_forest_ground"],
           "Winter": ["brown_mud", "rocks_ground_08", "forest_ground_06"]},
  "Rock": {"Spring": ["mossy_rock", "lichen_rock", "rock_3"],
           "Autumn": ["rock_04", "rock_face_04", "leaf_scattered_gravel"]}},
}

UA = {"User-Agent": "curl/8"}
PH_MAPS = (("Diffuse", "jpg", "Albedo"), ("nor_gl", "png", "Normal"), ("Rough", "jpg", "Roughness"),
           ("AO", "jpg", "AO"), ("Displacement", "jpg", "Height"))
ACG_MAPS = {"Color": "Albedo", "NormalGL": "Normal", "Roughness": "Roughness",
            "AmbientOcclusion": "AO", "Displacement": "Height"}


def fetch(url, timeout=300):
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=timeout) as r:
        return r.read()


def ids():
    return sorted({i for g in PLAN.values() for r in g.values() for s in r.values() for i in s})


def download_set(root, sid):
    d = root / "sets" / sid.replace("acg:", "")
    if d.is_dir() and len(list(d.iterdir())) >= 5:
        return sid, "cached"
    d.mkdir(parents=True, exist_ok=True)
    if sid.startswith("acg:"):
        a = sid[4:]
        z = zipfile.ZipFile(io.BytesIO(fetch(f"https://ambientcg.com/get?file={a}_2K-PNG.zip")))
        for info in z.infolist():
            key = info.filename.rsplit("_", 1)[-1].rsplit(".", 1)[0]
            if key in ACG_MAPS and "/" not in info.filename:
                (d / f"{ACG_MAPS[key]}.png").write_bytes(z.read(info))
        return sid, "ambientCG"
    files = json.loads(fetch(f"https://api.polyhaven.com/files/{sid}"))
    for key, fmt, name in PH_MAPS:
        x = files[key]["2k"][fmt]
        data = fetch(x["url"])
        if len(data) != x["size"]:
            raise OSError(f"{sid} {key}: {len(data)} != {x['size']} bytes")
        (d / f"{name}.{fmt}").write_bytes(data)
    return sid, "Poly Haven"


def download(root):
    root.mkdir(parents=True, exist_ok=True)
    json.dump(PLAN, open(root / "plan.json", "w"), indent=1)
    with cf.ThreadPoolExecutor(4) as ex:
        futs = {ex.submit(download_set, root, i): i for i in ids()}
        bad = []
        for f in cf.as_completed(futs):
            try:
                print(*f.result())
            except Exception as e:     # noqa: BLE001 - report every failed set, keep the others
                bad.append(futs[f]); print(futs[f], "FAILED", e)
    print(len(ids()), "sets, failed:", bad)
    return 1 if bad else 0


def stage(root, out):
    n = 0
    for group, roles in PLAN.items():
        g = out / group; g.mkdir(parents=True, exist_ok=True)
        for role, seasons in roles.items():
            for season, sets in seasons.items():
                for v, sid in enumerate(sets, start=1):
                    suffix = "" if v == 1 else f"_v{v}"
                    for p in sorted((root / "sets" / sid.replace("acg:", "")).iterdir()):
                        shutil.copyfile(p, g / f"{role}_{season}_{p.stem}{suffix}{p.suffix}"); n += 1
    print(n, "files staged in", out)


def preview(staging, dst):
    from PIL import Image, ImageDraw
    rows = [(g, r, s) for g, roles in PLAN.items() for r, ss in roles.items() for s in ss]
    T = 192
    sheet = Image.new("RGB", (220 + 3 * T, len(rows) * T), "white"); d = ImageDraw.Draw(sheet)
    for y, (g, r, s) in enumerate(rows):
        d.text((6, y * T + T // 2 - 14), f"{g}\n{r}\n{s}", fill="black")
        for v in range(3):
            suffix = "" if v == 0 else f"_v{v + 1}"
            p = next((staging / g).glob(f"{r}_{s}_Albedo{suffix}.*"))
            im = Image.open(p).convert("RGB"); im.draft("RGB", (512, 512))
            # a 1/4 crop at full res shows the grain the landscape shows up close; scaled to the tile
            sheet.paste(im.crop((0, 0, im.width // 4, im.height // 4)).resize((T, T)), (220 + v * T, y * T))
    sheet.save(dst, quality=88)
    print("wrote", dst)


if __name__ == "__main__":
    cmd, *args = sys.argv[1:]
    if cmd == "download":
        sys.exit(download(pathlib.Path(args[0])))
    elif cmd == "stage":
        stage(pathlib.Path(args[0]), pathlib.Path(args[1]))
    elif cmd == "preview":
        preview(pathlib.Path(args[0]), args[1])
