#!/usr/bin/env python3
"""Median-of-medians for a run-rp-bench-ab.sh OUTDIR, with the clock state of every round.

The ab script prints its own summary to stdout and keeps only the per-round logs, so a second
script is needed whenever several pairs have to be compared in one table.  Same-arm spread is
reported because a delta smaller than it is not a result.

  scripts/rp-ab-pair-summary.py /tmp/opencode/rp-bench/wmr-s0g [more dirs...]
"""
import os
import re
import statistics
import sys


def rounds(d):
    out = {}
    for f in sorted(os.listdir(d)):
        m = re.match(r"r(\d+)-(baseline|candidate)\.log", f)
        if not m:
            continue
        txt = open(os.path.join(d, f), errors="replace").read()
        gpu = [int(x) for x in re.findall(r"gpu_ns=(\d+)", txt)]
        clk = re.findall(
            r"gpu_clock dominant_mhz=(\d+) top_mhz=(\d+) below_top_pct=([\d.]+).*?p05_mhz=(\d+)",
            txt,
        )
        if not gpu or not clk:
            continue
        med = statistics.median(gpu)
        arm = m.group(2)
        out.setdefault(arm, []).append(med)
        # one clock line per round, keep the worst (most time below top)
        worst = max(clk, key=lambda c: float(c[2]))
        out.setdefault(arm + "_clk", []).append(worst)
    return out


for d in sys.argv[1:]:
    r = rounds(d)
    if "baseline" not in r or "candidate" not in r:
        print(f"{d}: incomplete")
        continue
    b, c = r["baseline"], r["candidate"]
    sb = max(b) - min(b)
    sc = max(c) - min(c)
    mb, mc = statistics.median(b), statistics.median(c)
    floor = max(sb, sc)
    dlt = mc - mb
    star = "*" if abs(dlt) > floor else " "
    for arm, vals in (("baseline", b), ("candidate", c)):
        clk = r[arm + "_clk"]
        top = clk[0][1]
        below = max(float(x[2]) for x in clk)
        p05 = min(int(x[3]) for x in clk)
        print(
            f"  {arm:<10} gpu_ns per round: {' '.join('%d' % v for v in vals)}"
            f"   (top {top} MHz, worst below_top {below}%, min p05 {p05} MHz)"
        )
    print(
        f"  {os.path.basename(d)}: {mb:.0f} -> {mc:.0f}  {dlt:+.0f} ns ({dlt / mb * 100:+.2f}%) {star}"
        f"  same-arm floor {floor:.0f} ns"
    )
    print()
