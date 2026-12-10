#!/usr/bin/env python3
"""acceptance: one capture with the owner's render settings. usage: run.py COL(old|tiles) VIEW LABEL REPO [extra he_perf_capture args]"""
import json, os, subprocess, sys
S = os.path.dirname(os.path.abspath(__file__)); REPO = sys.argv[4]
col, view, label = sys.argv[1], int(sys.argv[2]), sys.argv[3]
VIEWS = {1: "7795.838,113.462,-4011.834,69.634,-0.167", 4: "2811.128,2113.346,2811.128,-0.7853982,-0.4876162", 5: "20000,300,20000,2.0,-0.1"}
x, y, z, yaw, pitch = (float(t) for t in VIEWS[view].split(","))
if col == "tiles": x += 50000.0; z += 50000.0
os.makedirs(f"{S}/{col}/Saved", exist_ok=True)
json.dump({"ortho": False, "pitch": pitch, "pivot": 100.0, "position": [x, y, z], "yaw": yaw}, open(f"{S}/{col}/Saved/EditorView.json", "w"), indent=2)
# he_perf_capture writes its own config: the owner's render settings go in as --set (as the baseline's run_view.py did).
user = json.load(open(os.path.expanduser("~/Library/Application Support/HorizonEngine/config.json")))
KEYS = ["AASharpness", "AntiAliasing", "BloomEnabled", "BloomIntensity", "BloomThreshold", "DoFAperture", "DoFEnabled",
        "DoFFocusDistance", "DoFFocusRange", "GIIndirectIntensity", "GILightRadius", "GIReflBlur", "GIReflBounces",
        "GIReflIntensity", "GIReflMaxRoughness", "GIReflQuality", "GIReflectionsEnabled", "GIShadowQuality",
        "GlobalIlluminationEnabled", "GpuParticles", "MaterialQuality", "MaxFps", "MotionBlurEnabled", "OcclusionCulling",
        "RenderPath", "RenderScale", "RuntimeVirtualTextures", "SSAOEnabled", "SSAOIntensity", "SSAOMethod", "SSAORadius",
        "SSREnabled", "SSRIntensity", "SSRMaxRoughness", "SSRQuality", "SpecularAA", "SpecularAAStrength", "TextureQuality"]
sets = []
for c in user["CustomConfig"]:
    if c["Key"] in KEYS: sets += ["--set", f'{c["Key"]}={json.dumps(c["Value"])}']
cmd = ["python3", f"{REPO}/scripts/he_perf_capture.py", "--project", f"{S}/{col}/HEProject.heproj", "--label", label, "--out", f"{S}/raw",
       "--cfgdir", f"{S}/cfg", "--warmup", "900", "--frames", "120", "--env", "HE_HIDDEN_WINDOW=1",
       "--env", "HE_COLLAB_OFFLINE=1", "--env", "HE_BACKGROUND_FPS=0", "--env", "HE_SKIP_PROJECT_PREFLIGHT=1"] + sets + sys.argv[5:]
subprocess.run(cmd)
