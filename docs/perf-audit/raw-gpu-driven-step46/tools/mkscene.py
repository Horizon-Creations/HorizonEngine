"""The witness scenes of topic 384 PC-A (deterministic): python mkscene.py  ->  F:/hw384x/scenes/{feld16,feld64,feld256,dorf,alles}.hescene
Camera poses (x,y,z,yaw,pitch) stand in CAMS below; run.py reads them."""
import json, random, struct
from pathlib import Path

SRC = Path("F:/hw384x/cat_src")
TPL = Path("F:/hw384/docs/perf-audit/scenes/skyonly_noclouds.hescene")
CAMS = {   # near, mid, far; the field runs from z = 0 to -z, the village stands around z = -30
    "feld": {"nah": "0,1.8,5,0,-0.12", "mitte": "0,8,40,0,-0.18", "fern": "0,30,150,0,-0.2"},
    "dorf": {"nah": "0,1.8,12,0,0.05", "mitte": "0,12,70,0,-0.12", "fern": "0,60,260,0,-0.2"},
    "alles": {"nah": "0,1.8,12,0,0.05", "mitte": "0,20,90,0,-0.18", "fern": "0,80,320,0,-0.22"},
}


def ident(name):
    p = next(SRC.rglob(name + ".hasset"))
    d = open(p, "rb").read(4096)
    return list(struct.unpack_from("<QQ", d, d.index(b"META") + 14))


class Scene:
    def __init__(self, seed=1):
        self.rng = random.Random(seed)
        self.tpl = json.loads(TPL.read_text(encoding="utf-8"))
        ents = self.tpl["entities"]
        self.world = next(e for e in ents if e.get("parent") is None)
        self.ents = [e for e in ents if e is self.world or any(k in e.get("components", {}) for k in ("environment", "weather"))]
        self.ents.sort(key=lambda e: e is not self.world)   # the root first
        ids = {tuple(e["uuid"]) for e in self.ents}
        self.world["children"] = [c for c in self.world.get("children", []) if tuple(c) in ids]
        self.add([1, 1], (0, -0.5, 0), scale=(900, 1, 900))   # the ground: the built-in cube

    def add(self, mesh, pos, yaw=0.0, scale=1.0):
        s = scale if isinstance(scale, tuple) else (scale,) * 3
        mesh = ident(mesh) if isinstance(mesh, str) else mesh
        u = [self.rng.getrandbits(63), self.rng.getrandbits(63)]
        self.ents.append({"uuid": u, "name": f"P{len(self.ents)}", "parent": self.world["uuid"], "children": [], "components": {
            "transform": {"position": list(pos), "rotation": [0, yaw, 0], "scale": list(s)},
            "mesh": {"asset": mesh, "castsShadow": True, "receivesShadow": True, "visible": True}}})
        self.world["children"].append(u)

    def field(self, n, x0, z0):
        for i in range(n):
            for k in range(n):
                m = self.rng.choice(["SM_Feld_Weizen_4x4_N", "SM_Feld_Weizen_4x4_b_N", "SM_Feld_Gerste_4x4_N"])
                self.add(m, (x0 + (i - (n - 1) / 2) * 4, 0, z0 - 2 - k * 4), yaw=90 * self.rng.randrange(4))

    def village(self):
        self.add("SM_A_Palas_N", (0, 0, -60))
        self.add("SM_A_Stadtkirche_N", (55, 0, -70), yaw=-20)
        houses = ["SM_A_Reihenhaus_1_N", "SM_A_Reihenhaus_2_b_N", "SM_A_Reihenhaus_3_c_N", "SM_A_Kleinhaus_e_N", "SM_A_Stadthaus_N", "SM_A_Zunfthaus_N"]
        for side in (-1, 1):
            for k in range(8):
                self.add(houses[(k * 2 + (side > 0)) % 6], (side * 17, 0, -k * 12), yaw=90 * side)
        self.add("SM_A_Platzbrunnen_N", (0, 0, -20))
        for k in range(8): self.add("SM_MarketStall", ((-1) ** k * 6, 0, -4 - k * 4), yaw=90 * (-1) ** k)
        for k in range(6): self.add("SM_Heudieme_gross_N" if k % 2 else "SM_Heuhaufen_spitz_N", (-32 + k * 2.5, 0, 6 - 3 * (k % 2)), yaw=60 * k)
        for k in range(12): self.add("SM_Gras_hoch_4x4_N", (-8 + (k % 4) * 5.3, 0, 6 - (k // 4) * 5), yaw=90 * k)
        self.trees(16, 30, 70)

    def trees(self, n, r0, r1):
        for _ in range(n):
            x = self.rng.uniform(r0, r1) * self.rng.choice((-1, 1))
            self.add(self.rng.choice(["SM_Birke_A_N", "SM_Eiche_alt_N", "SM_Tree_Old_A"]), (x, 0, self.rng.uniform(-90, 20)), yaw=self.rng.uniform(0, 360), scale=self.rng.uniform(0.8, 1.2))

    def write(self, name):
        out = Path("F:/hw384x/scenes")
        out.mkdir(exist_ok=True)
        (out / f"{name}.hescene").write_text(json.dumps({"entities": self.ents, "levelScript": self.tpl.get("levelScript", {}), "version": self.tpl.get("version", "1.1")}), encoding="utf-8")
        print(name, len(self.ents), "entities")


if __name__ == "__main__":
    for n in (4, 8, 16):
        s = Scene(); s.field(n, 0, 0); s.write(f"feld{n * n}")
    s = Scene(); s.village(); s.write("dorf")
    s = Scene(); s.village(); s.trees(120, 60, 200); s.field(8, 80, 30); s.field(8, -80, 30); s.write("alles")
