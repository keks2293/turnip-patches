#!/usr/bin/env python3
"""Compare the RE4 NV12 A/B CSVs over scene-aligned windows.

The intro's startup stall ends around 15 s of MangoHud elapsed time; 15-35 s
is therefore the aligned video interval. 40-50 s is the 3D main-menu control.
Frametimes >= 100 ms are startup/loading stalls and are reported separately
from the steady-state mean so a single hitch does not dominate the comparison.

Usage: scripts/nv12-ab-report.py <results/raw> [suffix]
"""
import csv
import statistics
import sys
from pathlib import Path


WINDOWS = [("intro-aligned", 15.0, 35.0), ("menu-control", 40.0, 50.0)]


def load(path):
    lines = path.read_text().splitlines()
    rows = list(csv.DictReader(lines[2:]))
    data = []
    for r in rows:
        try:
            t = float(r["elapsed"]) / 1e9
            fps = float(r["fps"])
            ft = float(r["frametime"])
        except (KeyError, TypeError, ValueError):
            continue
        if 0.5 < fps < 1000:
            data.append((t, fps, ft, r))
    return data


def main() -> int:
    raw = Path(sys.argv[1] if len(sys.argv) > 1 else "results/raw")
    suffix = sys.argv[2] if len(sys.argv) > 2 else ""
    names = [f"nv12ab-{v}{suffix}.csv" for v in ("tiled", "fallback", "linear")]

    for name in names:
        path = raw / name
        if not path.is_file():
            print(f"{name}: missing", file=sys.stderr)
            return 1

    for name in names:
        data = load(raw / name)
        if not data:
            print(f"{name}: no usable samples", file=sys.stderr)
            return 1
        print(f"{name}: span {data[0][0]:.1f}..{data[-1][0]:.1f}s")
        for label, lo, hi in WINDOWS:
            sel = [d for d in data if lo <= d[0] < hi]
            fps = sorted(d[1] for d in sel)
            good = [d[2] for d in sel if d[2] < 100]
            stalls = len(sel) - len(good)
            if not sel:
                print(f"  {label}: EMPTY")
                continue
            ram = statistics.mean(float(d[3]["ram_used"]) / 1024 for d in sel)
            vram = statistics.mean(float(d[3]["gpu_vram_used"]) / 1024 for d in sel)
            print(
                f"  {label}: n={len(sel)} p25={fps[len(fps) // 4]:.2f} "
                f"med={statistics.median(fps):.2f} "
                f"mean_ft<100={statistics.mean(good) if good else float('nan'):.2f}ms "
                f"stalls={stalls} ram={ram:.2f}GiB vram={vram:.2f}GiB"
            )
    return 0


if __name__ == "__main__":
    sys.exit(main())
