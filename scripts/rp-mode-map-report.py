#!/usr/bin/env python3
"""Print the GMEM/SYSMEM crossover map measured by scripts/rp-mode-map.sh.

One table per shape, one row per render area, one column per draw count.  Each
cell reports the median gpu_ns of each forced mode, the price of GMEM relative to
SYSMEM, and whether that difference clears the noise floor (the widest same-mode
run-to-run spread in the cell, over clock-clean runs only).  Cells where the two
modes cannot be separated are marked '=', cells where GMEM is slower by more than
the floor are marked '<', cells where SYSMEM is slower are marked '>'.

If results/raw/rp-bench/map-decisions/<cell>.txt exists - one line per renderpass
from the diagnostic ICD, see scripts/rp-mode-map-decisions.sh - the cell also
shows what the shipped estimator chooses there, so a table reads as "what the
driver decides" against "which decision is faster and by how much".

Shapes are not comparable to each other in absolute ns (different GPU work); the
point of printing them together is the sign.  On the a740 the sign flips between
shape 2 and shape 3 while the estimator's reasoning does not, which is the result
this map exists to show (docs/a740-code-audit-2026-12-01.md sec 12.12/12.13).

Usage: scripts/rp-mode-map-report.py [mapdir]
"""
import math
import os
import re
import statistics
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAPDIR = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    REPO, "results", "raw", "rp-bench", "map")
DECDIR = os.path.join(REPO, "results", "raw", "rp-bench", "map-decisions")

# The GMEM bin each shape gets on the a740, from VSC_BIN_SIZE / GRAS_SC_BIN_CNTL in
# the rd dump of a prefer_gmem run at 1600x900: the colour+depth forward pass
# (shape 2) bins at 384x928, the colour-only blended pass (shape 3) at 1632x480,
# because the bin is sized from the on-chip footprint per pixel.  A shape that is
# not listed here gets no tiles column rather than a guessed one.
BINS = {2: (384, 928), 3: (1632, 480)}

SHAPE_NAMES = {
    0: "deferred chain, five passes",
    1: "five passes, static texture",
    2: "one forward pass, colour+depth, depth test",
    3: "one blended pass, colour loaded and stored",
}


def cell_stats(d):
    """-> {mode: (median, spread, n_clean, n_all)} from the ABBA logs of one cell."""
    runs = {}
    for name in sorted(os.listdir(d)):
        if not name.endswith(".log"):
            continue
        t = open(os.path.join(d, name), errors="replace").read()
        m = re.search(r"^gpu_ns\s+median=(\d+)", t, re.M)
        arm = re.search(r"^arm_env=(.*)$", t, re.M)
        if not m or not arm:
            continue
        mode = "gmem" if "prefer_gmem" in arm.group(1) else (
            "sysmem" if "prefer_sysmem" in arm.group(1) else None)
        if mode is None:
            continue
        dom = re.search(r"^gpu_clock dominant_mhz=(\d+|\?)", t, re.M)
        top = re.search(r"top_mhz=(\d+)", t)
        dv = int(dom.group(1)) if dom and dom.group(1) != "?" else None
        tv = int(top.group(1)) if top else None
        runs.setdefault(mode, []).append((int(m.group(1)), dv is not None and dv == tv))

    out = {}
    for mode, v in runs.items():
        clean = [x for x, c in v if c]
        use = clean if clean else [x for x, _ in v]
        out[mode] = (statistics.median(use), max(use) - min(use) if len(use) > 1 else 0,
                     len(clean), len(v))
    return out


def decision(cell):
    """The shipped estimator's steady-state pick for a cell, from the diagnostic ICD."""
    p = os.path.join(DECDIR, cell + ".txt")
    if not os.path.isdir(DECDIR) or not os.path.exists(p):
        return ""
    picks = [l.split()[-1] for l in open(p, errors="replace") if "selecting" in l]
    if not picks:
        return "[never tuned]"
    # The first passes of a run are decided with mean_samples=0, before the samples
    # metric exists, so only the last decision says anything about steady state.
    return "[est " + picks[-1][0] + "]"


def main():
    if not os.path.isdir(MAPDIR):
        sys.exit("no map at %s - run scripts/rp-mode-map.sh first" % MAPDIR)
    cells = {}
    for name in sorted(os.listdir(MAPDIR)):
        d = os.path.join(MAPDIR, name)
        if not os.path.isdir(d):
            continue
        m = re.match(r"^s(\d+)-(\d+)x(\d+)-d(\d+)(-\w+)?$", name)
        if not m:
            continue
        tag = (m.group(5) or "").lstrip("-")
        cells[(int(m.group(1)), int(m.group(2)), int(m.group(3)),
               int(m.group(4)), tag)] = cell_stats(d)
    if not cells:
        sys.exit("no cells under %s (expected s<shape>-<w>x<h>-d<draws>)" % MAPDIR)

    for (shape, tag) in sorted({(k[0], k[4]) for k in cells}):
        sub = {k: v for k, v in cells.items() if k[0] == shape and k[4] == tag}
        areas = sorted({(w, h) for (_, w, h, _, _) in sub})
        draws = sorted({d for (_, _, _, d, _) in sub})

        print("shape %d (%s)%s: GMEM vs SYSMEM, gpu_ns median of clock-clean runs"
              % (shape, SHAPE_NAMES.get(shape, "unknown"),
                 ("  [%s]" % tag) if tag else ""))
        print("cell = gmem/sysmem  price of GMEM relative to SYSMEM")
        print("  '<' GMEM slower beyond the noise floor   '>' SYSMEM slower   '=' inseparable")
        print()
        bins = BINS.get(shape)
        print("area        tiles " + "".join("%24s" % ("draws=%d" % d) for d in draws))
        for (w, h) in areas:
            tiles = (math.ceil(w / bins[0]) * math.ceil(h / bins[1])) if bins else "?"
            row = "%10s %5s " % ("%dx%d" % (w, h), tiles)
            for d in draws:
                st = sub.get((shape, w, h, d, tag))
                if not st or "gmem" not in st or "sysmem" not in st:
                    row += "%24s" % "-"
                    continue
                g, s = st["gmem"], st["sysmem"]
                price = (g[0] - s[0]) / s[0] * 100.0
                floor = max(g[1], s[1])
                mark = "<" if g[0] - s[0] > floor else ("+" if s[0] - g[0] > floor else "=")
                row += "%24s" % ("%d/%d %+.0f%%%s %s" % (
                    g[0], s[0], price, mark,
                    decision("s%d-%dx%d-d%d%s" % (shape, w, h, d,
                                                  ("-" + tag) if tag else ""))))
            print(row)
        print()

    print("The price is (gmem - sysmem)/sysmem over the medians of clock-clean runs;")
    print("a cell is marked only when the difference exceeds the widest same-mode")
    print("spread in that cell.  tiles = render area / bin, and in the GMEM stream")
    print("cffdump counts 1+tiles CP_DRAW_INDX_OFFSET per draw (measured: shape 2 at")
    print("1600x900 has 5 tiles and 48 draws for 8 draws of work, shape 3 has 2 tiles")
    print("and 16), i.e. the draw state is re-emitted once per bin.")


main()
