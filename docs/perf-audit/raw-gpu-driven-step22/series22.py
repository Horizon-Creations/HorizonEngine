"""Step 22 (topic 384): the witness series, every run through run22.py.

  python series22.py verify    # debug layer + HE_EXTRACT_VERIFY on, scenes b and d, new editor (+ base for the debug-layer WARN count)
  python series22.py pictures  # debug layer on, frame CAP, base/base and new/new controls + base/new pairs, scenes b and d, + forced grow
  python series22.py grow      # forced pool grow with an existing buffer (HE_GEO_POOL_KB=18), pictures vs the pictures run
  python series22.py posd      # positive control scene d: the load window from frame 0 (first upload, then 0 B)
  python series22.py perfd     # three more scene d reps (r4..r6), new editor first
  python series22.py perf      # no debug layer, 3 interleaved reps base/new on b and d (0 B steady window, GPU / CPU p50)

`base` = the editor before this step (HEAD 002ddd90a's D3D12Renderer.cpp, the rest of the tree the same), `new` = this step;
both snapshots of F:\\hw384t\\deploy\\Editor (base22 / new22) so a rebuild cannot change them mid-series.
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
EDITORS = {"base": r"F:\hw384t\base22\Editor\HorizonEditor.exe", "new": r"F:\hw384t\new22\Editor\HorizonEditor.exe"}
WARMUP = {"a": 600, "b": 600, "d": 1500}
CAP = 450


def run(label, scene, which, *extra):
    cmd = [sys.executable, str(HERE / "run22.py"), "D3D12", scene, label, "--editor", EDITORS[which], *extra]
    r = subprocess.run(cmd, capture_output=True, text=True)
    print((r.stdout or "").strip()[:400], (r.stderr or "").strip()[-200:], flush=True)


def main():
    mode = sys.argv[1]
    if mode == "verify":
        for scene in ("b", "d"):
            run(f"verify-{scene}-new", scene, "new", "--debug", "--warmup", str(WARMUP[scene]), "--frames", "300",
                "--env", "HE_EXTRACT_VERIFY=1")
            run(f"verify-{scene}-base", scene, "base", "--debug", "--warmup", str(WARMUP[scene]), "--frames", "300")
    elif mode == "pictures":
        for scene in ("b", "d"):
            for rep in (1, 2):
                for which in ("base", "new"):
                    run(f"pic-{scene}-{which}-r{rep}", scene, which, "--debug", "--cap", str(CAP))
            # HE_GEO_POOL_KB=1 is NOT a grow witness here: b and d have two meshes (sphere 17,952 + 12,288 B, cube 768 + 144 B), the
            # sphere comes first, so the pool grows once from "no buffer" and the cube fits. See the `grow` mode below.
            run(f"pic-{scene}-grow1-r1", scene, "new", "--debug", "--cap", str(CAP), "--env", "HE_GEO_POOL_KB=1")
    elif mode == "grow":
        # 18 KB holds either mesh's vertices alone (17,952 / 768 B) but not both: whichever comes second replaces an existing buffer
        # and the first mesh's bytes must survive the GPU-side copy, or the picture changes.
        for scene in ("b", "d"):
            for rep in (1, 2):
                run(f"pic-{scene}-grow18-r{rep}", scene, "new", "--debug", "--cap", str(CAP), "--env", "HE_GEO_POOL_KB=18")
    elif mode == "posd":
        run("pos-d-new-long", "d", "new", "--debug", "--warmup", "0", "--frames", "2600", "--env", "HE_EXTRACT_VERIFY=1")
    elif mode in ("perf", "perfd"):
        # perfd = three more interleaved scene d reps (r4..r6), new first: d's GPU p50 spread between reps (about 1 ms) was as big as
        # the delta, and r1..r3 always ran base first.
        reps, scenes, order = ((1, 2, 3), ("b", "d"), ("base", "new")) if mode == "perf" else ((4, 5, 6), ("d",), ("new", "base"))
        for rep in reps:
            for scene in scenes:
                for which in order:
                    run(f"perf-{scene}-{which}-r{rep}", scene, which, "--warmup", str(WARMUP[scene]), "--frames", "300")
    print("SERIES DONE", mode, flush=True)


if __name__ == "__main__":
    main()
