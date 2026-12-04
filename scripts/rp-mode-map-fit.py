#!/usr/bin/env python3
"""Ask whether the bandwidth estimator can be repaired by adding a GMEM overhead term.

The crossover map (results/rp-mode-map.log) measures, for every cell, which render
mode is actually faster.  The diagnostic logs (results/raw/rp-bench/map-decisions)
print the exact terms the shipped BANDWIDTH estimator used for the same cell:

    sysmem_bw = sysmem_pp * pixels + D
    gmem_bw   = (gmem_pp * pixels * 11 + D) / 10        select sysmem iff s <= g
    D         = mean_samples * draw_bandwidth_per_sample

so the model's answer is one line in the plane of those inputs, and the map says
which side of the line is right.  This script asks, for a family of candidate terms
added to the GMEM side, whether the family contains a member that reproduces the
measured sign in every cell, and if so how much room it leaves.

Each cell gives one linear constraint on the coefficients c_j of the new terms:

    measured SYSMEM faster  ->  sum_j c_j a_j(cell)  >  sysmem_bw - gmem_bw
    measured GMEM  faster   ->  sum_j c_j a_j(cell)  <  sysmem_bw - gmem_bw

A family with one term has a feasible interval, printed as (k_min, k_max) with the
two cells that pin it.  A family with two terms is scanned over the second
coefficient and reported as a feasible range.  Infeasible is a result too: the
script prints the pairs that contradict each other, which is the evidence for
"the model lacks a dimension" rather than an assertion of it.

The candidate terms (`tiles` is `vsc_tile_count` from the diagnostic log, the number of
times the GMEM path renders the draws; the physical story is cffdump's, audit 12.12: in
GMEM mode every draw is re-emitted once per tile, 48 CP_DRAW_INDX_OFFSET for 8 draws at
5 tiles.  Where a cell has no logged tile count the fallback is ceil(area / bin) and the
cell is marked):

    replay      (tiles - 1) * draws  a fixed cost per draw per extra tile
    tiles       (tiles - 1)          a fixed cost per extra tile
    prop-D      D                    the draw traffic, once per extra tile
    fixed       1                    the cost of having a binning pass at all
    exec        tiles * draws        every draw the tiled path executes: the binning pass
                                     runs the draw list once and the render pass runs it
                                     once per tile, so the tiled path executes tiles + 1
                                     times what the linear path executes once.  Unlike
                                     `replay` this is nonzero at one tile, so it can reach
                                     the small-frameback cells a per-tile charge cannot.
    replay+exec                      both, scanned: the second prices the binning pass
                                     separately from a rendered draw (a binning draw does
                                     no pixel work, so `exec` charges it too much)

Usage: scripts/rp-mode-map-fit.py [family ...]      # default: all of them
"""
import math
import os
import re
import statistics
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAPDIR = os.path.join(REPO, "results", "raw", "rp-bench", "map")
DECDIR = os.path.join(REPO, "results", "raw", "rp-bench", "map-decisions")

# Bin size per shape, from VSC_BIN_SIZE / GRAS_SC_BIN_CNTL in the rd dump of a
# prefer_gmem run at 1600x900 (shape 2 carries colour+depth on chip, shape 3 colour
# only).  Used only as a fallback: the driver picks its tile size per framebuffer, so
# the number of times it replays a draw is not ceil(area / bin) - measured, 640x512 with
# colour+depth gets vsc_tile_count = 1.  The real counts come from
# results/raw/rp-bench/tile-counts (scripts/rp-mode-tile-counts.sh).
BINS = {2: (384, 928), 3: (1632, 480)}
TILEDIR = os.path.join(REPO, "results", "raw", "rp-bench", "tile-counts")

CELL_RE = re.compile(r"^s(\d+)-(\d+)x(\d+)-d(\d+)(-\w+)?$")

BW_RE = re.compile(
    r"mean_samples=(\d+), draw_bandwidth_per_sample=([\d.]+), total_draw_call_bandwidth=(\d+), "
    r"render_areas\[0\]=(\d+)x(\d+), sysmem_bandwidth_per_pixel=(\d+), "
    r"gmem_bandwidth_per_pixel=(\d+), sysmem_bandwidth=(\d+), gmem_bandwidth=(\d+)"
    r"(?:, vsc_tile_count=(\d+), tile_replay_bandwidth=(\d+))?")

FAMILIES = {
    # Every family takes the whole cell, because two of them need the sample counter and
    # the pixel count as well as the tile and draw counts.
    "replay": lambda r: [(r["bins"] - 1) * r["draws"]],
    "tiles": lambda r: [max(r["bins"] - 1, 0)],
    "prop-D": lambda r: [r["D"] * max(r["bins"] - 1, 0)],
    "fixed": lambda r: [1],
    "exec": lambda r: [r["bins"] * r["draws"]],
    # The estimator's own per-draw term, charged to GMEM as well as to SYSMEM: k = 0.9
    # is "the 10x discount of draw traffic in GMEM does not apply".
    "D": lambda r: [r["D"]],
    # The same, restricted to passes where the draws do not survive each other: with
    # mean_samples at or below one sample per pixel, the on-chip buffer has no
    # read-modify-write to coalesce, so the discount has nothing to justify it.  This is
    # the form the RP_PIPE feature study points at (results/rp-mode-feature.log): the
    # measured SYSMEM advantage follows the depth test, which is what makes samples
    # fail, and the blended cells where GMEM genuinely wins all have samples-per-pixel
    # equal to the draw count.
    "sppD": lambda r: [r["D"] if r["mean_samples"] <= r["pixels"] else 0],
    # A flat per-pixel charge: the only other one-term family the map admits.
    "pixels": lambda r: [r["pixels"]],
    "fixed+replay": lambda r: [1, (r["bins"] - 1) * r["draws"]],
    "replay+exec": lambda r: [(r["bins"] - 1) * r["draws"], r["draws"]],
}

# A cell with the fields every family reads, used only to ask a family how many terms it
# has (families are lambdas of one row now, so the arity question needs a row).
PROBE = {"bins": 2, "draws": 8, "D": 1, "pixels": 1, "mean_samples": 1}

# What the two coefficients of the two-term families mean, for the report.
TERM_NAMES = {
    "fixed+replay": ("fixed", "per draw per extra tile"),
    "replay+exec": ("per draw per extra tile", "per draw in the binning pass"),
}


def model_terms(path):
    """The last bandwidth print with the samples metric available, i.e. steady state.

    A print from a build with the tile-replay charge enabled reports the charge and the
    already-augmented GMEM total; both are handled here so the fit sees the uncharged
    model, which is the model the question is about.
    """
    best = None
    for line in open(path, errors="replace"):
        m = BW_RE.search(line)
        if m and int(m.group(1)) > 0:
            best = m
    if not best:
        return None
    g = best.groups()
    replay = int(g[10]) if g[10] else 0
    return {
        "mean_samples": int(g[0]),
        "draw_bw": int(g[2]),
        "sysmem_pp": int(g[5]),
        "gmem_pp": int(g[6]),
        "sysmem_bw": int(g[7]),
        "gmem_bw": int(g[8]) - replay,
        "replay": replay,
        "tiles": int(g[9]) if g[9] else None,
    }


def measured(cell):
    """(gmem median, sysmem median, noise floor) of clock-clean runs, or None."""
    d = os.path.join(MAPDIR, cell)
    if not os.path.isdir(d):
        return None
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
    if "gmem" not in runs or "sysmem" not in runs:
        return None
    out = []
    for mode in ("gmem", "sysmem"):
        v = runs[mode]
        clean = [x for x, c in v if c]
        use = clean if clean else [x for x, _ in v]
        out.append((statistics.median(use), max(use) - min(use) if len(use) > 1 else 0))
    g, s = out
    return g[0], s[0], max(g[1], s[1])


def collect():
    """One row per map cell: the model's terms, the measurement, the constraint.

    The model's terms come from the diagnostic logs, which exist in two places:
    map-decisions (the shipped estimator, no tile count reported) and tile-counts (the
    build with the tile-replay term, which prints vsc_tile_count).  The second is
    preferred, because the tile count is what the terms are fitted against and it is not
    derivable from a bin size: the driver chooses the tile size per framebuffer.
    """
    names = set()
    for d in (DECDIR, TILEDIR):
        if os.path.isdir(d):
            names |= {f[:-4] for f in os.listdir(d) if f.endswith(".txt")}
    rows = []
    for cell in sorted(names):
        m = CELL_RE.match(cell)
        if not m:
            continue
        shape, w, h, draws = (int(m.group(i)) for i in (1, 2, 3, 4))
        if shape not in BINS:
            continue
        t = model_terms(os.path.join(TILEDIR, cell + ".txt")) \
            if os.path.exists(os.path.join(TILEDIR, cell + ".txt")) else None
        if not t or t["tiles"] is None:
            t = model_terms(os.path.join(DECDIR, cell + ".txt")) or t
        meas = measured(cell)
        if not t or not meas:
            continue
        g_ns, s_ns, floor = meas
        if abs(g_ns - s_ns) <= floor:
            rows.append({"cell": cell, "skip": "inseparable"})
            continue
        bw, bh = BINS[shape]
        assumed = t.get("tiles") is None
        tiles = t["tiles"] if not assumed else math.ceil(w / bw) * math.ceil(h / bh)
        rows.append({
            "cell": cell, "shape": shape, "w": w, "h": h, "draws": draws, "bins": tiles,
            "assumed": assumed, "pixels": w * h, "want_gmem": (g_ns - s_ns) < -floor,
            "delta_pct": (g_ns - s_ns) / s_ns * 100.0,
            "gap": t["sysmem_bw"] - t["gmem_bw"], "D": t["draw_bw"],
            "mean_samples": t["mean_samples"],
            "sysmem_bw": t["sysmem_bw"], "gmem_bw": t["gmem_bw"], "terms": t,
        })
    return [r for r in rows if "skip" not in r], [r for r in rows if "skip" in r]


def fit_single(cells, family):
    """Feasible interval for the one coefficient of a one-term family."""
    lo, hi, lo_cell, hi_cell = None, None, None, None
    wrong_zero = []
    for r in cells:
        a = FAMILIES[family](r)[0]
        if a == 0:
            # The term cannot reach this cell; note whether the model is already wrong.
            if r["want_gmem"] != (r["gap"] > 0):
                wrong_zero.append(r["cell"])
            continue
        k = r["gap"] / a
        if r["want_gmem"]:  # need charge < gap
            if hi is None or k < hi:
                hi, hi_cell = k, r["cell"]
        else:               # need charge > gap
            if lo is None or k > lo:
                lo, lo_cell = k, r["cell"]
    return lo, hi, lo_cell, hi_cell, wrong_zero


def fit_two(cells, family):
    """Scan the second coefficient; report the feasible range of the first.

    Generic in both coefficient vectors, so the first term need not be the constant 1: a
    cell contributes the constraint `c1 * a1 + c2 * a2 > gap` or `< gap` depending on the
    measured sign, `a1 == 0` means no `c1` can reach that cell, and both coefficients are
    kept nonnegative because a term that made GMEM *cheaper* is not an overhead term.

    The reported margin is the worst relative distance to a constraint over all cells at
    the best point of the scan: min over cells of (charge - gap) / gap where a charge is
    needed, and (gap - charge) / gap where headroom must remain.  A pair worth shipping
    should have a margin of the same order as the one-term fits; a pair at 5% is fitted
    to the map rather than to the GPU.
    """
    def coef(r):
        return FAMILIES[family](r)

    # A cell where the model already answers SYSMEM (gap <= 0) but the measurement says
    # GMEM is faster cannot be repaired by adding a charge to GMEM at all.  None in the
    # current map; listed when it appears so a future map cannot be quietly mis-fit.
    unfixable = [r["cell"] for r in cells if r["gap"] <= 0 and r["want_gmem"]]

    best = None  # (margin, c2, c1_lo, c1_hi, c1_mid)
    for e in range(0, 36):
        c2 = 0.0 if e == 0 else 10.0 ** (2.0 + (e - 1) * 0.2)
        lo, hi, ok = 0.0, float("inf"), True
        for r in cells:
            a1, a2 = coef(r)
            room = r["gap"] - c2 * a2
            if a1 == 0:
                if (room > 0) != r["want_gmem"]:
                    ok = False  # this cell is fixed by c2 alone, and fixed the wrong way
                    break
                continue
            k = room / a1
            if r["want_gmem"]:
                hi = min(hi, k)
            else:
                lo = max(lo, k)
        if not ok or lo >= hi:
            continue
        mid = (lo + hi) / 2.0
        worst = float("inf")
        for r in cells:
            a1, a2 = coef(r)
            if r["gap"] <= 0 or (a1 == 0 and a2 == 0):
                continue  # the model already answers this one the measured way
            charge = mid * a1 + c2 * a2
            m = ((charge - r["gap"]) if not r["want_gmem"] else (r["gap"] - charge)) / r["gap"]
            worst = min(worst, m)
        if best is None or worst > best[0]:
            best = (worst, c2, lo, hi, mid, unfixable)
    return best


def scan_shift(cells):
    """Family `k * (tiles + alpha) * draws` for alpha in [-1, 1].

    The physically expected range is 0 < alpha < 1: the tiled path executes the draw list
    once in the binning pass and once per tile, and a binning draw costs a fraction of a
    rendered one (vertex shading and binning, no rasterisation or blend).  `replay` is
    alpha = -1, `exec` is alpha = 0, so the shift is the one free choice the form has.

    For each alpha the feasible k interval comes from the same bounds as a one-term fit,
    and the correctness count is over every constrained cell at k = sqrt(k_min * k_max),
    which includes the one-tile cells: they are unreachable only at alpha = -1, where the
    coefficient vanishes there.
    """
    print("\n--- exec+a: charge k * (tiles + alpha) * draws")
    print("%7s %12s %12s %8s %8s %9s  %s" % (
        "alpha", "k_min", "k_max", "room", "correct", "worst", "pins"))
    for i in range(0, 41):
        alpha = -1.0 + i * 0.05
        lo, hi, lo_c, hi_c = None, None, None, None
        for r in cells:
            a = (r["bins"] + alpha) * r["draws"]
            if a <= 0:
                continue
            k = r["gap"] / a
            if r["want_gmem"]:
                if hi is None or k < hi:
                    hi, hi_c = k, r["cell"]
            else:
                if lo is None or k > lo:
                    lo, lo_c = k, r["cell"]
        if lo is None or hi is None or lo >= hi:
            print("%7.2f %12.4g %12.4g %8s %s" % (
                alpha, lo or 0, hi or 0, "none",
                "%s wants k > %s, %s wants k < %s" % (lo_c, "%.3g" % lo if lo else "-",
                                                      hi_c, "%.3g" % hi if hi else "-")))
            continue
        mid = math.sqrt(lo * hi)
        ok = 0
        worst = float("inf")
        for r in cells:
            a = (r["bins"] + alpha) * r["draws"]
            charge = mid * a
            right = (charge > r["gap"]) != r["want_gmem"]
            ok += right
            if r["gap"] > 0 and a != 0:
                worst = min(worst, ((charge - r["gap"]) if not r["want_gmem"]
                                    else (r["gap"] - charge)) / r["gap"])
        print("%7.2f %12.4g %12.4g %8.2fx %6d/%d %8.0f%%  %s / %s" % (
            alpha, lo, hi, hi / lo, ok, len(cells), worst * 100.0, lo_c, hi_c))


SHIPPED_REPLAY = 2 << 20  # TILE_REPLAY_BANDWIDTH in 0053/0056, in the model's bytes.


def residual(cells):
    """The interval left for a fixed GMEM cost once the shipped replay term is applied.

    For a cell the total GMEM charge is `fixed + SHIPPED_REPLAY * (tiles - 1) * draws`, and
    the constraint is the same as everywhere else: a cell measured SYSMEM-faster needs the
    charge above its gap, a cell measured GMEM-faster needs it below.  Subtracting the
    shipped part from every gap turns it into a one-term fit, so the answer is one interval
    plus the two cells that pin it - and, because the interesting cells are the ones the
    replay term cannot reach at all, a per-cell list of what a fixed cost inside that
    interval would change.
    """
    lo, hi, lo_c, hi_c = 0.0, float("inf"), None, None
    reached, unreachable = [], []
    for r in cells:
        shipped = SHIPPED_REPLAY * max(r["bins"] - 1, 0) * r["draws"]
        room = r["gap"] - shipped          # what a fixed cost still has to make up
        if r["want_gmem"]:
            k = room
            if k < hi:
                hi, hi_c = k, r["cell"]
        else:
            k = room
            if k > lo:
                lo, lo_c = k, r["cell"]
        (unreachable if r["bins"] <= 1 else reached).append((r, room))

    print("\n--- fixed cost with the replay term already at %.4g (0053/0056)" % SHIPPED_REPLAY)
    if lo >= hi:
        print("no feasible fixed cost: %s needs > %.4g, %s needs < %.4g (contradiction %.1fx)"
              % (lo_c, lo, hi_c, hi, lo / hi if hi > 0 else float("inf")))
    else:
        print("%.4g < fixed < %.4g  (room %.2fx, pins: %s below, %s above)"
              % (lo, hi, hi / lo, lo_c, hi_c))
    mid = math.sqrt(max(lo, 0.0) * hi) if lo < hi else None
    print("%-22s %6s %9s %12s %7s %-12s %s" % (
        "cell", "tiles", "gap", "still owed", "meas", "model says", "a fixed cost at %s would"
        % ("%.3g" % mid if mid else "the midpoint")))
    for r, room in sorted(reached + unreachable, key=lambda x: (x[0]["shape"], x[0]["pixels"], x[0]["draws"])):
        charged = mid is not None and (mid + SHIPPED_REPLAY * max(r["bins"] - 1, 0) * r["draws"]) > r["gap"]
        now = "SYSMEM" if r["gap"] < 0 else "GMEM"
        after = "SYSMEM" if charged else "GMEM"
        right = (after == "SYSMEM") != r["want_gmem"]
        print("%-22s %6d %9.3g %12.3g %+6.0f%% %-12s %s%s" % (
            r["cell"] + ("?" if r["assumed"] else ""), r["bins"], r["gap"], room,
            r["delta_pct"], now,
            "right" if right else "wrong",
            "" if r["bins"] > 1 else "  (one tile: only a fixed cost reaches this cell)"))
    if mid:
        fixed_right = sum(1 for r, _ in reached + unreachable
                          if ((mid + SHIPPED_REPLAY * max(r["bins"] - 1, 0) * r["draws"]) > r["gap"]) != r["want_gmem"])
        now_right = sum(1 for r, _ in reached + unreachable if (r["gap"] < 0) != r["want_gmem"])
        print("cells answered correctly: %d of %d now, %d with a fixed cost of %.3g"
              % (now_right, len(cells), fixed_right, mid))


def main():
    argv = sys.argv[1:]
    fams = [f for f in (argv or list(FAMILIES)) if f in FAMILIES]
    run_scan = "exec+a" in (argv or ["exec+a"])
    cells, skipped = collect()
    if not cells:
        sys.exit("no usable cells: run scripts/rp-mode-map.sh and rp-mode-map-decisions.sh")

    print("%d map cells constrain the model (%d skipped: %s)" % (
        len(cells), len(skipped), ", ".join(r["cell"] for r in skipped) or "none"))
    print("want: shape 2 measured SYSMEM faster in every cell, shape 3 measured GMEM faster")
    print()
    print("%-14s %12s %12s %8s %-24s %-24s %s" % (
        "family", "k_min", "k_max", "room", "pins k_min", "pins k_max", "cells the term cannot reach"))
    for fam in fams:
        if len(FAMILIES[fam](PROBE)) == 1:
            lo, hi, lo_c, hi_c, unreachable = fit_single(cells, fam)
            if lo is None or hi is None:
                print("%-14s %12s %12s %8s %-24s %-24s %d" % (
                    fam, lo if lo is not None else "-", hi if hi is not None else "-",
                    "-", lo_c or "-", hi_c or "-", len(unreachable)))
                continue
            verdict = "%.2fx" % (hi / lo) if lo < hi else "none"
            print("%-14s %12.4g %12.4g %8s %-24s %-24s %d" % (
                fam, lo, hi, verdict, lo_c, hi_c, len(unreachable)))
            if lo < hi:
                mid = math.sqrt(lo * hi)
                print("   %.3g < k < %.3g, e.g. 10^%.2f; %d cell(s) stay wrong at any k: %s"
                      % (lo, hi, math.log10(mid), len(unreachable), ", ".join(unreachable)))
        else:
            best = fit_two(cells, fam)
            n1, n2 = TERM_NAMES.get(fam, ("first", "second"))
            if not best:
                print("%-14s no feasible (%s, %s) over the scanned range" % (fam, n1, n2))
            else:
                margin, c2, lo, hi, mid, unfixable = best
                print("%-14s best point: %s=%.4g, %s=%.4g (first term feasible %.4g..%.4g), "
                      "worst-cell margin %+.0f%%%s" % (
                          fam, n2, c2, n1, mid, lo, hi, margin * 100.0,
                          "" if not unfixable else
                          "; %d cell(s) no positive charge can fix: %s"
                          % (len(unfixable), ", ".join(unfixable))))

    if "residual" in (argv or []) or not argv:
        residual(cells)

    if run_scan:
        scan_shift(cells)

    print()
    print("How to read it: a family is feasible when room > 1, i.e. one coefficient keeps")
    print("every measured sign; the two pinning cells are the ones a patch must quote.  A")
    print("cell the term cannot reach (coefficient 0 there: one bin) stays whatever the")
    print("old model said, so a feasible family can still leave measured losses unfixed.")
    print()
    print("A '?' after a cell name means the tile count is the ceil(area / bin) fallback")
    print("rather than vsc_tile_count from the driver.  Per-cell detail for the one-term")
    print("families:")
    for fam in [f for f in fams if len(FAMILIES[f](PROBE)) == 1]:
        print("\n--- %s: charge k * %s" % (fam, fam))
        print("%-22s %8s %6s %10s %7s %11s %11s %10s" % (
            "cell", "pixels", "tiles", "D", "meas", "sysmem_bw", "gmem_bw", "bound on k"))
        for r in cells:
            a = FAMILIES[fam](r)[0]
            bound = "unreachable" if a == 0 else ("k < %.4g" % (r["gap"] / a) if r["want_gmem"]
                                                  else "k > %.4g" % (r["gap"] / a))
            cell = r["cell"] + ("?" if r["assumed"] else "")
            print("%-22s %8d %6d %10.3g %+6.0f%% %11.3g %11.3g %10s" % (
                cell, r["pixels"], r["bins"], r["D"], r["delta_pct"],
                r["sysmem_bw"], r["gmem_bw"], bound))


main()
