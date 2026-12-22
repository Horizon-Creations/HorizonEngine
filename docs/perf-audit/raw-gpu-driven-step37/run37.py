"""Step 37 (topic 384): scene a main-thread foliage cost, replay off/on x GPU path/CPU path, 3 interleaved reps.
Reuses step 34's ab34.py (editor F:\\hw384t\\deploy, project F:\\hw384x); output goes to this folder's raw/.

  python run37.py          then   python scopes37.py f37A f37C r37A r37C
f = replay off (HE_FOLIAGE_MEMO=0, the moving camera's cost), r = replay on (editor default); A = GPU path, C = CPU (HE_FOLIAGE_GPU=0).
"""
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "raw-gpu-driven-step34"))
import ab34  # noqa: E402

ab34.OUT = HERE
CASES = [("f37A", ["HE_FOLIAGE_MEMO=0"]), ("f37C", ["HE_FOLIAGE_MEMO=0", "HE_FOLIAGE_GPU=0"]),
         ("r37A", []), ("r37C", ["HE_FOLIAGE_GPU=0"])]
for rep in (1, 2, 3):
    for tag, env in CASES:
        argv = ["ab34.py", "D3D12", "a", "still", "1", str(rep), "--perf", "--tag", tag, "--set", "AntiAliasing=0"]
        for e in env:
            argv += ["--env", e]
        sys.argv = argv
        ab34.main()
