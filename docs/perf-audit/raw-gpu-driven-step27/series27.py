"""Step 27 (topic 384): the OpenGL witness series, every run through run27.py.

  python series27.py verify    # HE_GPU_CULL=1 HE_GPU_CULL_VERIFY=1 HE_EXTRACT_VERIFY=1, scenes b and d (+ an HE_GPU_CULL=0 control run)
  python series27.py debug     # HE_GL_DEBUG=1 on the plain GPU path (no verify readbacks): no MEDIUM/HIGH message
  python series27.py pool      # the same as verify on b and d with HE_GEO_POOL_KB=18: the geometry pool must grow with data in it
  python series27.py perfd     # scene d, 3 interleaved reps of base / new HE_GPU_CULL=0 / new HE_GPU_CULL=1 / new HE_GL_INDIRECT_COUNT=0
  python series27.py perfb     # the same on scene b (perfa: scene a)
  python series27.py pictures  # frame 900 (b) and 1300 (d): cpu/cpu, gpu/gpu controls, cpu/gpu pairs, the base editor

`base` = the editor before this step (HEAD's OpenGL path: no pool, no GPU cull), `new` = this step; both snapshots of
F:\\hw384t\\deploy\\Editor (new26 is the base: step 26 left the GL backend alone) so a rebuild cannot change them mid-series.
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
EDITORS = {"base": r"F:\hw384t\new26\Editor\HorizonEditor.exe", "new": r"F:\hw384t\new27\Editor\HorizonEditor.exe"}
WARMUP = {"a": 600, "b": 600, "d": 1500}
CAP = {"b": 900, "d": 1300}   # the scene is async-loaded: at 450 b (3 s of wall time) can still be the empty view, d needs ~1000 frames
# HE_SHADOW_CACHE=0 in every run: on a still camera the shadow cache skips the whole pass after the first frames (step 20), which
# would leave the GPU shadow cull with nothing to witness or to measure.
SC0 = "HE_SHADOW_CACHE=0"
CPU, GPU = [SC0, "HE_GPU_CULL=0"], [SC0, "HE_GPU_CULL=1", "HE_GPU_CULL_VERIFY=1", "HE_EXTRACT_VERIFY=1"]


def run(label, scene, which, *extra, env=()):
    cmd = [sys.executable, str(HERE / "run27.py"), scene, label, "--editor", EDITORS[which], *extra]
    for e in env:
        cmd += ["--env", e]
    r = subprocess.run(cmd, capture_output=True, text=True)
    print((r.stdout or "").strip()[:500], (r.stderr or "").strip()[-200:], flush=True)


def main():
    mode = sys.argv[1]
    if mode == "verify":
        for scene in ("b", "d"):
            run(f"verify-{scene}-gpu", scene, "new", "--warmup", str(WARMUP[scene]), "--frames", "300", env=GPU)
            run(f"verify-{scene}-nocount", scene, "new", "--warmup", str(WARMUP[scene]), "--frames", "300", env=GPU + ["HE_GL_INDIRECT_COUNT=0"])
            run(f"verify-{scene}-cpu", scene, "new", "--warmup", str(WARMUP[scene]), "--frames", "300", env=CPU)
    elif mode == "debug":
        for scene in ("b", "d"):
            run(f"debug-{scene}-gpu", scene, "new", "--warmup", str(WARMUP[scene]), "--frames", "300", env=[SC0, "HE_GPU_CULL=1", "HE_GL_DEBUG=1"])
    elif mode == "pool":
        # 18 KB holds either mesh of b/d (sphere first, then cube) but not both, so the second one grows the pool with data in it.
        for scene in ("b", "d"):
            run(f"pool-{scene}-gpu", scene, "new", "--warmup", str(WARMUP[scene]), "--frames", "300", env=GPU + ["HE_GEO_POOL_KB=18"])
    elif mode == "pictures":   # frame CAP: cpu/cpu and gpu/gpu controls + the cpu/gpu pairs, scenes b and d (diff27.py reads img/*.ppm)
        for scene in ("b", "d"):
            for rep in (1, 2):
                run(f"pic-{scene}-cpu-r{rep}", scene, "new", "--cap", str(CAP[scene]), env=CPU)
                run(f"pic-{scene}-gpu-r{rep}", scene, "new", "--cap", str(CAP[scene]), env=[SC0, "HE_GPU_CULL=1"])
            run(f"pic-{scene}-base", scene, "base", "--cap", str(CAP[scene]), env=[SC0])
    elif mode in ("perfd", "perfb", "perfa"):
        scene = mode[-1]
        for rep in [int(x) for x in sys.argv[2:]] or (1, 2, 3):   # `series27.py perfd 4 5` adds reps
            for tag, which, env in (("base", "base", [SC0]), ("newcpu", "new", CPU), ("newgpu", "new", [SC0, "HE_GPU_CULL=1"]),
                                    ("newnocount", "new", [SC0, "HE_GPU_CULL=1", "HE_GL_INDIRECT_COUNT=0"])):
                run(f"perf-{scene}-{tag}-r{rep}", scene, which, "--warmup", str(WARMUP[scene]), "--frames", "300", env=env)
    print("SERIES DONE", mode, flush=True)


if __name__ == "__main__":
    main()
