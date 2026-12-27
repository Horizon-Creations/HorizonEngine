"""exp.py: a private editor (own APPDATA) opens the project copy given and exports it through its MCP bridge; prints the build log's cluster lines and the pak size"""
import json, os, subprocess, sys, time
from pathlib import Path
X = Path("F:/hw384x"); ED = Path("F:/hw384b/deploy/Editor"); sys.path.insert(0, str(ED))
import he_mcp
proj, out, minutes = sys.argv[1], X / sys.argv[2], float(sys.argv[3]) if len(sys.argv) > 3 else 9
ad = X / "ad"; cfg = ad / "HorizonEngine"; cfg.mkdir(parents=True, exist_ok=True)
(cfg / "config.json").write_text(json.dumps({"LastProjectPath": f"F:/hw384x/{proj}/{proj}.heproj"}))
ep = cfg / "mcp-endpoint.json"; ep.unlink(missing_ok=True)
env = os.environ | {"APPDATA": str(ad), "HE_MCP": "1", "HE_HIDDEN_WINDOW": "1", "HE_SKIP_PROJECT_PREFLIGHT": "1", "HE_COLLAB_OFFLINE": "1", "HE_NET_LOOPBACK_ONLY": "1", "HE_D3D_ADAPTER": "amd"}
env.update(kv.split("=", 1) for kv in sys.argv[4:])
p = subprocess.Popen([str(ED / "HorizonEditor.exe")], cwd=ED, env=env, stdout=open(X / "exp.log", "w"), stderr=subprocess.STDOUT)
def call(b, n, a={}):
    r = b.request("tools/call", {"name": n, "arguments": a}); r = r.get("result", r); return json.loads(r["content"][0]["text"]) if r.get("content") else r
try:
    t = time.time()
    while not ep.exists() and time.time() - t < 60: time.sleep(.5)
    b = he_mcp.Bridge(str(ep)); time.sleep(3)
    print(call(b, "project_package", {"outputDir": str(out), "targetPlatform": "Host", "incremental": False, "startupScene": "Content/Scenes/Main.hescene", "profile": "Development"}))
    while time.time() - t < 60 * minutes:
        time.sleep(1); s = call(b, "project_build_status")
        if not s.get("running", True): break
    print({k: v for k, v in s.items() if k != "log"}, "s", round(time.time() - t))
    for l in s.get("log", []):
        if l.get("severity") not in ("info", "Info", 0) or any(w in l["text"].lower() for w in ("cluster", "pak", "dag")): print(l["severity"], l["text"][:300])
finally:
    p.terminate(); p.wait(20)
