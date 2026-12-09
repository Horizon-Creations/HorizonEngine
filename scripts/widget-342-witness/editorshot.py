"""Hidden editor on a scratch game / app project with the widget designer open; one ImGui frame each
(EditorUiShot: HE_DUMP_UI + trigger file). appProject comes from the scratch .heproj."""
import json, os, shutil, subprocess, sys, time, pathlib
rhi = int(sys.argv[1]); backend = {0: "opengl", 1: "vulkan", 2: "d3d11", 3: "d3d12"}[rhi]
from PIL import Image

root = pathlib.Path("F:/hw342b/uiproj")
deploy = pathlib.Path("F:/hw342b/deploy/Editor")
shutil.rmtree(root, ignore_errors=True)
for kind in ("game", "app"):
    d = root / kind
    (d / "Content" / "UI").mkdir(parents=True)
    asset = d / "Content" / "UI" / "PauseMenu.hasset"
    shutil.copy(deploy / "EngineContent/Widgets/Game/PauseMenu.hasset", asset)
    proj = d / f"{kind}.heproj"
    proj.write_text(json.dumps({"name": kind, "appProject": kind == "app"}))
    appdata = d / "appdata"
    (appdata / "HorizonEngine").mkdir(parents=True)
    state = {"tabs": [{"label": "PauseMenu", "path": asset.as_posix()}], "active": 1}
    (appdata / "HorizonEngine" / "config.json").write_text(json.dumps({
        "RHI": rhi, "LastProjectPath": proj.as_posix(),
        "CustomConfig": [{"Key": "openTabs:" + proj.as_posix(), "Value": json.dumps(state)}]}))
    shots, trigger = d / "shots", d / "trigger.txt"
    env = dict(os.environ, APPDATA=str(appdata), HE_HIDDEN_WINDOW="1", HE_BACKGROUND_FPS="0",
               HE_SKIP_PROJECT_PREFLIGHT="1", HE_COLLAB_OFFLINE="1",
               HE_DUMP_UI=str(shots), HE_DUMP_UI_TRIGGER=str(trigger))
    p = subprocess.Popen([str(deploy / "HorizonEditor.exe")], env=env,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(30)  # project open + layout settle
        tmp = d / "trigger.tmp"
        tmp.write_text(f"{kind} 12 122 44 click")   # the PauseMenu tab
        os.replace(tmp, trigger)   # whole line or nothing
        out = shots / f"{kind}-011.bmp"
        for _ in range(60):
            if out.exists() and not trigger.exists():
                break
            time.sleep(1)
        img = Image.open(out).convert("RGB")
        img.save(f"F:/hw342b/shots/widget-342-designer-{kind}-project-{backend}.png")
        print(kind, img.size)
    finally:
        p.kill()
        p.wait()
