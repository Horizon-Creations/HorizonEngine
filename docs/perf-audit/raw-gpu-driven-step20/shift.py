"""Step 20 (topic 384): the floating-origin shift witness on the PC backends, one game run per call.

  python shift.py <export_dir> <rhi D3D12|D3D11|Vulkan> <case base|post> <shift 0|1> <cap> <tag>

`export_dir`: an exported game (a copy of F:\\hwfg\\out356 with the runtime of the build under test laid over it).
One run = one hidden-window game start. With shift=1 HE_GAME_SHIFT_AT moves the world origin by 1000 m at frame SHIFT_AT
and nothing else moves (the camera stands still), so the picture of the shift frame (cap = SHIFT_AT + 1: the capture holds
the frame before it) must equal the no-shift picture of the same frame. `post`: TAA + motion blur + SSR on, the screen-space
history that a shift used to break (HE::ReprojectionOrigin). The shadow-cache log line of every frame that drew a page,
and the validation / debug-layer line count, come from the game's log; the picture goes to img/<tag>.ppm, the log to
log/<tag>.log next to this file's F:\\hw384s counterpart.
"""
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

OUT = Path(r"F:\hw384s")
SHIFT_AT = 150


def main():
    exp, rhi, case, shift, cap, tag = sys.argv[1:7]
    exp = Path(exp)
    cfg = [("GameBackend", rhi), ("GameWindowMode", "Windowed"), ("GameWindowWidth", 1280), ("GameWindowHeight", 720),
           ("GameVSync", False), ("PauseOnFocusLoss", False)]
    if case == "post":
        cfg += [("AntiAliasing", 3), ("MotionBlurEnabled", True), ("SSREnabled", True)]
    (exp / "data" / "config.json").write_text(
        json.dumps({"CustomConfig": [{"Key": k, "Value": v} for k, v in cfg]}, indent=2), encoding="utf-8-sig")
    (OUT / "img").mkdir(exist_ok=True)
    (OUT / "log").mkdir(exist_ok=True)
    ppm = OUT / "img" / f"{tag}.ppm"
    ppm.unlink(missing_ok=True)
    log = exp / "HorizonEngine.log"
    log.unlink(missing_ok=True)
    env = dict(os.environ, HE_HIDDEN_WINDOW="1", HE_BACKGROUND_FPS="0", HE_SKY_TIME="30", HE_GPU_DEBUG="1",
               HE_SHADOW_CACHE_LOG="1", HE_CAPTURE_FRAME=cap, HE_CAPTURE_PATH=str(ppm),
               HE_EXIT_AFTER_FRAMES=str(int(cap) + 4))
    env.pop("HE_GAME_SHIFT_AT", None)
    if shift == "1":
        env["HE_GAME_SHIFT_AT"] = str(SHIFT_AT)
    try:
        rc = subprocess.run([str(exp / "FgWitness.exe")], cwd=exp, env=env, capture_output=True, text=True, timeout=60).returncode
    except subprocess.TimeoutExpired:
        rc = "hang-at-exit (killed)"   # the game exits "cleanly" in the log and then does not leave: the known D3D exit noise
    text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    shutil.copyfile(log, OUT / "log" / f"{tag}.log") if log.exists() else None
    val = len(re.findall(r"Vulkan validation:|D3D12 debug layer:|D3D11 debug|OpenGL debug \[", text))
    errs = len(re.findall(r"\[ERROR\]", text))
    cache = re.findall(r"shadow cache frame (\d+): (\d+) pages drawn", text)
    # The frames from the start of the shift on that drew pages (the first frames draw everything once).
    after = [(int(f), int(n)) for f, n in cache if int(n) > 0 and int(f) >= SHIFT_AT - 5]
    print(f"{tag}: rc={rc} picture={'yes' if ppm.exists() else 'NO'} validation={val} errors={errs} "
          f"cache-pages-after-frame-{SHIFT_AT - 5}={after[:8]}")


if __name__ == "__main__":
    main()
