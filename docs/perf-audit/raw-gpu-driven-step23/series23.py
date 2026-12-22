"""Step 23 (topic 384): the witness series, every run through run23.py.

  python series23.py verify    # debug layer + HE_GPU_CULL=1 HE_GPU_CULL_VERIFY=1, scenes b and d (+ an HE_GPU_CULL=0 run for the debug-layer WARN count)
  python series23.py pictures  # debug layer on, frame CAP: cpu/cpu and gpu/gpu controls + cpu/gpu pairs, scenes b and d
  python series23.py perfd     # no debug layer, scene d, 3 interleaved reps of base23 / new HE_GPU_CULL=0 / new HE_GPU_CULL=1
  python series23.py perfb     # the same on scene b

`base` = the editor before this step (HEAD's D3D12Renderer.cpp), `new` = this step; both snapshots of F:\\hw384t\\deploy\\Editor
(base23 / new23) so a rebuild cannot change them mid-series.
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
EDITORS = {"base": r"F:\hw384t\base23\Editor\HorizonEditor.exe", "new": r"F:\hw384t\new23\Editor\HorizonEditor.exe"}
WARMUP = {"a": 600, "b": 600, "d": 1500}
CAP = 450
# HE_SHADOW_CACHE=0 in every run: on a still camera the shadow cache skips the whole pass after the first frames (step 20), which
# would leave the GPU shadow cull with nothing to witness or to measure.
SC0 = "HE_SHADOW_CACHE=0"
CPU, GPU = [SC0, "HE_GPU_CULL=0"], [SC0, "HE_GPU_CULL=1", "HE_GPU_CULL_VERIFY=1"]


def run(label, scene, which, *extra, env=()):
    cmd = [sys.executable, str(HERE / "run23.py"), scene, label, "--editor", EDITORS[which], *extra]
    for e in env:
        cmd += ["--env", e]
    r = subprocess.run(cmd, capture_output=True, text=True)
    print((r.stdout or "").strip()[:500], (r.stderr or "").strip()[-200:], flush=True)


def main():
    mode = sys.argv[1]
    if mode == "verify":
        for scene in ("b", "d"):
            run(f"verify-{scene}-gpu", scene, "new", "--debug", "--warmup", str(WARMUP[scene]), "--frames", "300", env=GPU)
            run(f"verify-{scene}-cpu", scene, "new", "--debug", "--warmup", str(WARMUP[scene]), "--frames", "300", env=CPU)
    elif mode == "pictures":
        for scene in ("b", "d"):
            for rep in (1, 2):
                run(f"pic-{scene}-cpu-r{rep}", scene, "new", "--debug", "--cap", str(CAP), env=CPU)
                run(f"pic-{scene}-gpu-r{rep}", scene, "new", "--debug", "--cap", str(CAP), env=[SC0, "HE_GPU_CULL=1"])
    elif mode in ("perfd", "perfb"):
        scene = mode[-1]
        for rep in (1, 2, 3):
            for tag, which, env in (("base", "base", [SC0]), ("newcpu", "new", CPU), ("newgpu", "new", [SC0, "HE_GPU_CULL=1"])):
                run(f"perf-{scene}-{tag}-r{rep}", scene, which, "--warmup", str(WARMUP[scene]), "--frames", "300", env=env)
    print("SERIES DONE", mode, flush=True)


if __name__ == "__main__":
    main()
