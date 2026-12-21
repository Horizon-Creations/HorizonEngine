"""Per-frame p50 of the foliage scopes of the perf runs (profile.json of ab34.py --perf), one line per run, then the pair medians.

  python scopes.py <tag-gpu> <tag-cpu>        e.g. gpuB cpuB: runs D3D12-a-still-c1<tag>-perf-r<N>
"""
import glob
import json
import statistics
import sys
from pathlib import Path

RAW = Path(__file__).resolve().parent / "raw"
SCOPES = ["ExtractFoliage", "FoliageGpuJobs", "D3D12::FoliageCull", "D3D12::FoliageCluster"]


def p50(v):
    return statistics.median(v) if v else 0.0


def main():
    tags = sys.argv[1:]
    rows = {}
    for tag in tags:
        for path in sorted(glob.glob(str(RAW / f"D3D12-a-still-c1{tag}-perf-r*.profile.json"))):
            frames = json.load(open(path))["frames"]
            per = {s: p50([sum(c["ms"] for c in f["cpu"] if c["n"] == s) for f in frames]) for s in SCOPES}
            per["gpu"] = p50([f["gpuMs"] for f in frames])
            per["foliage"] = per["ExtractFoliage"] + per["D3D12::FoliageCull"] + per["D3D12::FoliageCluster"]
            rows.setdefault(tag, []).append(per)
            print(f"{Path(path).name[:-13]:42s} " + "  ".join(f"{k.split('::')[-1]} {per[k]:.3f}" for k in per))
    for tag, rs in rows.items():
        print(f"{tag:10s} median of {len(rs)}: " + "  ".join(f"{k.split('::')[-1]} {p50([r[k] for r in rs]):.3f}" for k in rs[0]))


if __name__ == "__main__":
    main()
