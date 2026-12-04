#!/usr/bin/env python3
"""Per-draw cost of each render mode, from the crossover map, at the driver's tile counts.

The map (results/rp-mode-map.log) measures gpu_ns for the same framebuffer rendered with
4, 8, 16 and 32 draws.  Differencing those four points removes everything that does not
depend on the draw count - clearing and resolving the attachments, the CCU work, the tile
markers - and leaves the cost of executing a draw in that mode:

    slope = (t(32 draws) - t(4 draws)) / 28      ns per draw

The estimator charges draw traffic to both modes equally (`total_draw_call_bandwidth` is
the same term on both sides), so a difference between the two slopes is a dimension the
model cannot see.  `tiles` is vsc_tile_count from the diagnostic build: in GMEM the draw
list is executed once by the binning pass and once per tile, so the expected ratio of the
GMEM slope to the SYSMEM slope is (1 + tiles) if every execution costs the same.

Read it per shape: shape 2 renders with a depth attachment and a depth test, shape 3 is
colour-only with blending.  If GMEM only pays the extra executions in one of them, the
missing dimension is not "draws" but "draws in the presence of X", and no single
coefficient can fix both - which is what scripts/rp-mode-map-fit.py shows for the whole
family k * (tiles + alpha) * draws.

Usage: scripts/rp-mode-draw-slope.py [results/raw/rp-bench/map]
"""
import os
import re
import statistics
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CELL_RE = re.compile(r"^s(\d+)-(\d+)x(\d+)-d(\d+)(-\w+)?$")
TILE_RE = re.compile(r"vsc_tile_count=(\d+)")


def medians(cell, root):
    """(gmem median, sysmem median, floor, clean?) for one cell directory, or None."""
    d = os.path.join(root, cell)
    runs = {}
    for name in sorted(os.listdir(d)):
        if not name.endswith(".log"):
            continue
        t = open(os.path.join(d, name), errors="replace").read()
        m = re.search(r"^gpu_ns\s+median=(\d+)", t, re.M)
        arm = re.search(r"^arm_env=(.*)$", t, re.M)
        if not m or not arm:
            continue
        mode = ("gmem" if "prefer_gmem" in arm.group(1) else
                "sysmem" if "prefer_sysmem" in arm.group(1) else None)
        if mode:
            dom = re.search(r"^gpu_clock dominant_mhz=(\d+|\?)", t, re.M)
            top = re.search(r"top_mhz=(\d+)", t)
            clean = (dom and top and dom.group(1) != "?"
                     and int(dom.group(1)) == int(top.group(1)))
            runs.setdefault(mode, []).append((int(m.group(1)), clean))
    if "gmem" not in runs or "sysmem" not in runs:
        return None
    out = []
    for mode in ("gmem", "sysmem"):
        v = runs[mode]
        use = [x for x, c in v if c] or [x for x, _ in v]
        out.append((statistics.median(use), max(use) - min(use) if len(use) > 1 else 0))
    return out[0][0], out[1][0], max(out[0][1], out[1][1])


def tiles(cell):
    """vsc_tile_count from the diagnostic run of the same cell, or None."""
    p = os.path.join(REPO, "results", "raw", "rp-bench", "tile-counts", cell + ".txt")
    if not os.path.exists(p):
        return None
    found = TILE_RE.findall(open(p, errors="replace").read())
    return int(found[-1]) if found else None


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        REPO, "results", "raw", "rp-bench", "map")
    if not os.path.isabs(root):
        root = os.path.join(REPO, root)
    groups = {}
    for name in sorted(os.listdir(root)):
        m = CELL_RE.match(name)
        if m and os.path.isdir(os.path.join(root, name)):
            shape, w, h, draws = (int(m.group(i)) for i in (1, 2, 3, 4))
            groups.setdefault((shape, w, h), {})[draws] = name

    print("ns per draw, by differencing the draw counts of one framebuffer")
    print("%-16s %6s %6s %11s %11s %8s   %s" % (
        "framebuffer", "shape", "tiles", "gmem ns/draw", "sysmem ns/draw", "ratio",
        "where the two modes cross"))
    for key in sorted(groups):
        shape, w, h = key
        pts = {}
        for draws, name in sorted(groups[key].items()):
            med = medians(name, root)
            if med:
                pts[draws] = med
        if 4 not in pts or 32 not in pts:
            continue
        g = (pts[32][0] - pts[4][0]) / 28.0
        s = (pts[32][1] - pts[4][1]) / 28.0
        t = tiles(groups[key][32]) or tiles(groups[key][4])
        # The smallest measured draw count decides which mode wins when draws are few:
        # that is the regime where a per-draw charge would have to work.
        few = min(pts)
        verdict = "GMEM %+.0f%%" % ((pts[few][0] - pts[few][1]) / pts[few][1] * 100.0)
        print("%-16s %6d %6s %11.0f %11.0f %7.2fx   d%d %s" % (
            "%dx%d" % (w, h), shape, t if t else "?", g, s, (g / s if s else 0.0),
            few, verdict))

    print("""
`tiles` is the driver's own vsc_tile_count, so the GMEM slope is what (1 + tiles) draw
executions cost - the binning pass plus one render pass per tile - and the SYSMEM slope is
one execution.  A ratio near 1 means the extra executions are free; a ratio near 1 + tiles
means they cost what they physically are.""")


main()
