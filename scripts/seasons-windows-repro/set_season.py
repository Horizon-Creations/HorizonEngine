import json, sys
# py set_season.py <season 0..4> [tod]  -> edits the Sky in the copied project's scene (test setup only)
p = r"F:\hw330f\proj40\Content\StartupScene.hescene"
d = json.load(open(p, encoding="utf-8"))
n = 0
for e in d["entities"]:
    c = e.get("components", {})
    for k, v in c.items():
        if "dayNightCycle" in v:
            v["season"] = float(sys.argv[1]); v["dayNightCycle"] = False; v["timeOfDay"] = float(sys.argv[2]) if len(sys.argv) > 2 else 0.55
            n += 1
    if "landscapeWorld" in c:   # the project's Terrain is bound to the Mix material (no seasons): the Mountains season material instead
        c["material"]["asset"] = [0x412, 1]
        n += 100
json.dump(d, open(p, "w", encoding="utf-8"), indent=4)
print("sky components set:", n)
