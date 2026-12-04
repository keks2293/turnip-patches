#!/usr/bin/env python3
"""Report a mode-estimator change against the crossover map, cell by cell.

Two measurement trees, joined by cell name (s<shape>-<area>-d<draws>):

  results/raw/rp-bench/patch-check     scripts/rp-mode-patch-check.sh: the same .so on
                                       both arms, the candidate flag on one of them, so
                                       the delta is the change alone.
  results/raw/rp-bench/map             scripts/rp-mode-map.sh: the two forced modes, so
                                       the cell's best achievable gpu_ns and the winner.

For every cell it prints the two arms, whether their difference clears the noise floor
(the widest same-arm run-to-run spread of clock-clean runs), and how the candidate arm
sits against the better forced mode.  That last column is the whole point: a decision
change is right when it lands on the forced winner's time, not merely when it moves.

Read the two shapes against each other.  Shape 2 (depth-tested forward pass) is the
shape where GMEM loses, so the candidate should move it down onto the SYSMEM row;
shape 3 (blended pass, attachment loaded) is where GMEM wins, so the candidate should
not move anything and must stay on the GMEM row.  A cell where the candidate moved the
wrong way is a regression of the patch, and its size is the forced spread.

Usage: scripts/rp-mode-patch-check-report.py [--flag tile_replay] [--check patch-check-k2m]
"""
import math
import os
import re
import statistics
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RAW = os.path.join(REPO, "results", "raw", "rp-bench")
CHECKDIR = os.path.join(RAW, "patch-check")
MAPDIR = os.path.join(RAW, "map")

BINS = {2: (384, 928), 3: (1632, 480)}
CELL_RE = re.compile(r"^s(\d+)-(\d+)x(\d+)-d(\d+)(-\w+)?$")


def runs_of(directory):
    """-> {arm_env: [(gpu_ns_median, clock_clean)]} for one cell's ABBA logs."""
    out = {}
    for name in sorted(os.listdir(directory)):
        if not name.endswith(".log"):
            continue
        t = open(os.path.join(directory, name), errors="replace").read()
        m = re.search(r"^gpu_ns\s+median=(\d+)", t, re.M)
        arm = re.search(r"^arm_env=(.*)$", t, re.M)
        if not m or not arm:
            continue
        dom = re.search(r"^gpu_clock dominant_mhz=(\d+|\?)", t, re.M)
        top = re.search(r"top_mhz=(\d+)", t)
        dv = int(dom.group(1)) if dom and dom.group(1) != "?" else None
        tv = int(top.group(1)) if top else None
        out.setdefault(arm.group(1).strip(), []).append((int(m.group(1)), dv is not None and dv == tv))
    return out


def summarise(pairs):
    """-> (median, spread, n_clean, n_all), clock-clean runs preferred."""
    clean = [x for x, c in pairs if c]
    use = clean if clean else [x for x, _ in pairs]
    return (statistics.median(use), max(use) - min(use) if len(use) > 1 else 0,
            len(clean), len(pairs))


def main():
    argv = sys.argv[1:]
    flag, check = "tile_replay", "patch-check"
    for i, a in enumerate(argv):
        if a == "--flag" and i + 1 < len(argv):
            flag = argv[i + 1]
        elif a == "--check" and i + 1 < len(argv):
            check = argv[i + 1]
    CHECKDIR = os.path.join(RAW, check)
    tile_dir = os.path.join(RAW, "tile-counts")
    if not os.path.isdir(CHECKDIR):
        sys.exit("no %s - run scripts/rp-mode-patch-check.sh first" % CHECKDIR)

    cells = {}
    for name in sorted(os.listdir(CHECKDIR)):
        d = os.path.join(CHECKDIR, name)
        m = CELL_RE.match(name)
        if not os.path.isdir(d) or not m:
            continue
        runs = runs_of(d)
        on = [v for k, v in runs.items() if flag in k]
        off = [v for k, v in runs.items() if flag not in k]
        if len(on) != 1 or len(off) != 1:
            print("!! %s: %d off / %d on arms" % (name, len(off), len(on)))
            continue
        shape, w, h, draws = (int(m.group(i)) for i in (1, 2, 3, 4))
        forced = {}
        md = os.path.join(MAPDIR, name)
        if os.path.isdir(md):
            for arm_env, pairs in runs_of(md).items():
                mode = "gmem" if "prefer_gmem" in arm_env else (
                    "sysmem" if "prefer_sysmem" in arm_env else None)
                if mode:
                    forced[mode] = summarise(pairs)
        cells[(shape, w, h, draws, name)] = (summarise(off[0]), summarise(on[0]), forced)

    if not cells:
        sys.exit("no cells under %s" % CHECKDIR)

    for shape in sorted({k[0] for k in cells}):
        sub = {k: v for k, v in cells.items() if k[0] == shape}
        areas = sorted({(k[1], k[2]) for k in sub})
        draws = sorted({k[3] for k in sub})
        print("shape %d: default vs default+%s, same .so (clock-clean medians); "
              "forced = the map of scripts/rp-mode-map.sh" % (shape, flag))
        hdr = "area        tiles " + "".join("%34s" % ("draws=%d" % d) for d in draws)
        print(hdr)
        for (w, h) in areas:
            # The driver's own tile count for the cell, read from the diagnostic log
            # (scripts/rp-mode-tile-counts.sh).  The ceil(area / bin) fallback is marked
            # with '~' because it is not what the driver uses: it picks a tile size per
            # framebuffer, so 640x512 with colour+depth renders in one tile.
            tiles, cell = "?", None
            for k in sorted(sub):
                if k[1] == w and k[2] == h:
                    cell = k[4]
                    break
            if cell:
                tl = os.path.join(tile_dir, cell + ".txt")
                if os.path.exists(tl):
                    m = re.search(r"vsc_tile_count=(\d+)", open(tl, errors="replace").read())
                    tiles = m.group(1) if m else "?"
            if tiles == "?":
                bw, bh = BINS.get(shape, (0, 0))
                tiles = "~%d" % (math.ceil(w / bw) * math.ceil(h / bh)) if bw else "?"
            row = "%10s %5s " % ("%dx%d" % (w, h), tiles)
            for d in draws:
                key = next((k for k in sub if k[1] == w and k[2] == h and k[3] == d), None)
                if not key:
                    row += "%34s" % "-"
                    continue
                off, on, forced = sub[key]
                floor = max(off[1], on[1])
                delta = on[0] - off[0]
                mark = "*" if abs(delta) > floor else " "
                best = None
                if "gmem" in forced and "sysmem" in forced:
                    best = min(forced["gmem"][0], forced["sysmem"][0])
                gap = "" if best is None else "  vs best %+.0f%%" % ((on[0] - best) / best * 100)
                row += "%34s" % ("%d->%d %+.1f%%%s%s" % (off[0], on[0], delta / off[0] * 100,
                                                         mark, gap))
            print(row)
        print()

    print("'*' means the delta exceeds the widest same-arm spread in that cell.  'vs best'")
    print("is the candidate arm against the better of the two forced modes of the map, so")
    print("0% means the estimator now gets the cell as right as forcing the mode does.")


main()
