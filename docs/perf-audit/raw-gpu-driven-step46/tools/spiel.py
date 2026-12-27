"""spiel.py <export dir> <rhi> [K=V ...]: the exported game, hidden, 600 frames; its cluster lines"""
import json, os, re, subprocess, sys
from pathlib import Path
d = Path("F:/hw384x") / sys.argv[1]; rhi = sys.argv[2]
c = d / "data/config.json"; j = json.loads(c.read_text(encoding="utf-8-sig"))
for k, v in {"GameBackend": rhi, "GameWindowMode": "Windowed", "GameWindowWidth": 1280, "GameWindowHeight": 720, "GameVSync": False, "PauseOnFocusLoss": False}.items():
    j["CustomConfig"] = [e for e in j["CustomConfig"] if e["Key"] != k] + [{"Key": k, "Value": v}]
c.write_text(json.dumps(j))
exe = next(p for p in d.glob("*.exe"))
env = os.environ | {"HE_HIDDEN_WINDOW": "1", "HE_EXIT_AFTER_FRAMES": "600", "HE_CLUSTER_STATS": "1", "HE_D3D_ADAPTER": "nvidia", "HE_VK_DEVICE": "nvidia", "HE_NET_LOOPBACK_ONLY": "1"} | dict(a.split("=", 1) for a in sys.argv[3:])
p = subprocess.Popen([str(exe)], cwd=d, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try: rc = p.wait(70)
except subprocess.TimeoutExpired: p.kill(); rc = "killed"
t = "\n".join(f.read_text(encoding="utf-8", errors="replace") for f in d.rglob("HorizonEngine.log"))
print(rhi, "rc", rc, "dags", len(re.findall(r"cluster DAG of", t)), "errors", len(re.findall(r"\[ERROR\]", t)))
for k in ("camera", "shadow"):
    m = re.findall(r"cluster LOD \(" + k + r"[^)]*\) (\d+) instances, (\d+) triangles", t); print(k, m[-1:] )
print("\n".join(l[:200] for l in t.splitlines() if "[ERROR]" in l)[:800])
