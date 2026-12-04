#!/usr/bin/env python3
"""Report the steady-state cost of mode exploration in the profiled autotuner.

The quantity a lock changes is invisible in the medians this repository normally
compares. With the probability resolved at 99/1 the tuner still runs 1 renderpass in
100 on the mode it has already measured to be slower; that moves the mean and the tail
and leaves the median alone, so `run-rp-bench-ab.sh` reports +0.0% for a change that
removes that tail completely. This script therefore counts cycles, not medians.

A run of this vehicle is bimodal and the two modes are known: the resolved mode sits at
the median and the other mode sits at a tight cluster 40-45 percent above it (measured:
158.5 us and 225-235 us for shape 2 at 1600x900, matching the forced-mode numbers in
results/rp-mode-map.log). Everything else in between is a devfreq or scheduler event, so
the classification is data-driven rather than threshold-driven:

    center    median of the cycles above 1.15 x median   (the other mode's cluster)
    losing    within 8 percent of center
    noise     above 1.15 x median but not in that cluster

and per run it reports the losing fraction and

    tax = fraction_losing * (mean_losing - median_winning)

which is the part of mean gpu_ns that exploring the losing mode adds. The price of a
lock is tax_baseline - tax_candidate over the same cycle window, and it is a result only
if it exceeds the spread of the same arm across rounds.

Runs are compared over their last `--tail` cycles: the lock needs 30 s of wall clock, so
the first ~60 percent of a long run is exploration for both drivers and comparing whole
runs dilutes the effect. `--block` prints the losing-cycle count in fixed blocks, which
is what shows the lock as a step rather than as a difference of averages.

Usage:
  scripts/rp-profiled-lock-report.py DIR [--tail 150000] [--block 24000]

DIR holds r<round>-<arm>.log files as written by scripts/run-rp-bench-ab.sh. Runs are
excluded unless the GPU held its top clock state: gpu_ns scales with the clock
(scripts/clock-attribution.py), and the shape-0 round of docs/a740-code-audit-2026-12-01.md
12.18 read +18% with dominant_mhz == top_mhz, which is why below_top_pct from
scripts/gpu-clock-wrap.py gates the comparison (--max-below) and not just the dominant
state.
"""

import argparse
import collections
import os
import re
import statistics
import sys

CYCLE_RE = re.compile(r"^cycle=(\d+) gpu_ns=(\d+)")
CLOCK_RE = re.compile(r"gpu_clock dominant_mhz=(\d+) top_mhz=(\d+)"
                      r"(?: below_top_pct=([\d.]+))?")
OTHER_MODE_MIN = 1.15   # a cycle this much above the median is a candidate for the other mode
CLUSTER_TOL = 0.08      # and it belongs to that mode's cluster within this tolerance


def parse(path):
    cycles, clock = [], None
    with open(path, errors="replace") as f:
        for line in f:
            m = CYCLE_RE.match(line)
            if m:
                cycles.append(int(m.group(2)))
            elif clock is None:
                m = CLOCK_RE.search(line)
                if m:
                    clock = (int(m.group(1)), int(m.group(2)),
                             float(m.group(3)) if m.group(3) is not None else None)
    return cycles, clock


def classify(values):
    """Split a window into the two modes, treating everything outside both as noise."""
    med = statistics.median(values)
    above = [v for v in values if v > med * OTHER_MODE_MIN]
    if not above:
        return {"n": len(values), "median": med, "mean": statistics.mean(values),
                "n_lost": 0, "frac": 0.0, "mean_lost": 0.0, "gap": 0.0, "tax": 0.0,
                "n_noise": 0, "ratio": 0.0, "p95": sorted(values)[int(0.95 * (len(values) - 1))]}
    center = statistics.median(above)
    lost = [v for v in above if abs(v - center) <= center * CLUSTER_TOL]
    noise = len(above) - len(lost)
    m_lost = statistics.mean(lost) if lost else 0.0
    frac = len(lost) / len(values)
    return {
        "n": len(values),
        "median": med,
        "mean": statistics.mean(values),
        "n_lost": len(lost),
        "frac": frac,
        "mean_lost": m_lost,
        "gap": m_lost - med if lost else 0.0,
        "tax": frac * (m_lost - med) if lost else 0.0,
        "n_noise": noise,
        "ratio": m_lost / med if lost else 0.0,
        "p95": sorted(values)[int(0.95 * (len(values) - 1))],
    }


def clock_clean(clock, max_below):
    """Whether a run may be compared by gpu_ns.

    dominant == top is not enough: a run that spent 15% of its time at 475 MHz is
    still 'dominant 680' and its gpu_ns is pulled up by a few percent, which is the
    size of the effects here.  Runs recorded before gpu-clock-wrap.py reported
    below_top_pct fall back to the dominant-state test and say so in the table.
    """
    if clock is None:
        return False
    dom, top, below = clock
    if dom != top:
        return False
    return below is None or below <= max_below


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--tail", type=int, default=150000,
                    help="cycles compared at the end of each run (default 150000)")
    ap.add_argument("--block", type=int, default=24000,
                    help="block size of the losing-cycle table (default 24000)")
    ap.add_argument("--max-below", type=float, default=1.0,
                    help="reject a run whose GPU spent more than this percent of its time "
                         "below the top clock state (default 1.0)")
    args = ap.parse_args()

    runs = collections.defaultdict(list)
    for name in sorted(os.listdir(args.dir)):
        if not name.endswith(".log"):
            continue
        cyc, clock = parse(os.path.join(args.dir, name))
        if not cyc:
            continue
        runs[name.rsplit("-", 1)[1][:-4]].append({"name": name, "cycles": cyc, "clock": clock})
    for who in ("baseline", "candidate"):
        if who not in runs:
            sys.exit(f"no r<N>-{who}.log with per-cycle lines in {args.dir}")

    for who in sorted(runs):
        print(f"== {who}")
        for r in sorted(runs[who], key=lambda r: r["name"]):
            ok = clock_clean(r["clock"], args.max_below)
            r["clean"] = ok
            full = classify(r["cycles"])
            tail = classify(r["cycles"][-args.tail:])
            lost_idx = [i for i, v in enumerate(r["cycles"])
                        if abs(v - full["mean_lost"]) <= full["mean_lost"] * CLUSTER_TOL] if full["n_lost"] else []
            blocks = {i // args.block for i in lost_idx}
            last_block = (max(blocks) + 1) * args.block if blocks else None
            clk = "none"
            if r["clock"]:
                dom, top, below = r["clock"]
                clk = f"{dom}/{top}" + (f"/{below:.2f}%" if below is not None else "")
            print(f"  {r['name']:<22} clk {clk:<14} n={full['n']:>6} median={full['median']:>7.0f} "
                  f"lost={full['n_lost']:>5} ({100 * full['frac']:.2f}%) x{full['ratio']:.2f} "
                  f"tail_lost={tail['n_lost']:>4} ({100 * tail['frac']:.2f}%) "
                  f"tax_full={full['tax']:>5.0f} tax_tail={tail['tax']:>5.0f} "
                  f"noise={full['n_noise']:>4} last_lost_block_end={last_block}"
                  f"{'' if ok else '   NOT CLOCK CLEAN - excluded'}")

    print()
    print(f"losing cycles per block of {args.block} (a step to zero is the lock)")
    for who in ("baseline", "candidate"):
        for r in sorted(runs[who], key=lambda r: r["name"]):
            if not r.get("clean"):
                continue
            cyc = r["cycles"]
            full = classify(cyc)
            if not full["n_lost"]:
                print(f"  {who[:4]:<5} {r['name']:<22} no losing cluster")
                continue
            lo, hi = full["mean_lost"] * (1 - CLUSTER_TOL), full["mean_lost"] * (1 + CLUSTER_TOL)
            row = [str(sum(1 for v in cyc[s:s + args.block] if lo <= v <= hi))
                   for s in range(0, len(cyc), args.block)]
            print(f"  {who[:4]:<5} {r['name']:<22} {' '.join(x.rjust(5) for x in row)}")

    clean = {who: [r for r in runs[who] if r.get("clean")] for who in ("baseline", "candidate")}
    b = [classify(r["cycles"][-args.tail:]) for r in clean["baseline"]]
    c = [classify(r["cycles"][-args.tail:]) for r in clean["candidate"]]
    if not b or not c:
        sys.exit("no clock-clean runs in both arms")

    print()
    print(f"compared over the last {args.tail} cycles of each run")
    print(f"{'metric':<22} {'baseline':>12} {'floor':>10} {'candidate':>12} {'delta':>12}")
    for key, label in (("median", "median gpu_ns"), ("mean", "mean gpu_ns"),
                       ("frac", "losing fraction pct"), ("gap", "mode gap ns"),
                       ("tax", "exploration tax")):
        scale = 100.0 if key == "frac" else 1.0
        vb = statistics.median([s[key] for s in b]) * scale
        vc = statistics.median([s[key] for s in c]) * scale

        def spread(ss):
            vals = [s[key] * scale for s in ss]
            return max(vals) - min(vals) if len(vals) > 1 else 0.0

        floor = max(spread(b), spread(c))
        mark = "*" if abs(vc - vb) > floor else " "
        print(f"{label:<22} {vb:>12.2f} {floor:>10.2f} {vc:>12.2f} {vc - vb:>+11.2f} {mark}")
    print()
    print("'*' = larger than the widest same-arm spread over the rounds. The exploration tax")
    print("is losing_fraction * (mean_losing - median_winning): what the tuner pays per cycle")
    print("for keeping one renderpass in a hundred on the mode it has measured slower.")


if __name__ == "__main__":
    main()
