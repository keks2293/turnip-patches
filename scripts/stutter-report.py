#!/usr/bin/env python3
"""Frametime tail (stutter) statistics of MangoHud CSVs, for A/B game rounds.

    scripts/stutter-report.py [--lo 40] [--hi 120] results/.../*.csv

Why not just p50 fps: on this device the menu of RE4 runs against a clock-clamped GPU,
so the median sits on a ceiling (historically 26.6-26.8 in the 40-50 s window, now 25.0
with the core held at 680 MHz) and cannot show anything.  The question "did the driver
start to stutter" is a question about the tail and about how often a frame takes much
longer than the median of its own run, so this reports both, plus the covariates that
explain a run (temperature, core clock): a round measured at 71 C on a clamped clock is
not comparable to a round at 56 C, whatever the packet counts say.

CSV layout of this MangoHud build: two lines of metadata, then a header line.  The
`elapsed` column is in NANOSECONDS.  Samples with fps < 1 are the game not drawing
(load screens, first frames of an intro) and are counted separately instead of being
fed into the percentiles.  Comparisons are only valid round-to-round with the driver
sha256 recorded next to the CSV (run-game-ab.sh writes it into the .info sidecar).

No FPS claim is made by any number printed here; see docs/analysis.md section 15 for
the noise floor of this rig (p50 spread between equivalent runs up to 24-43 ms, so an
effect below ~40% cannot be separated in principle).
"""
from __future__ import annotations

import argparse
import csv
import glob
import statistics as st
import sys


def read(path: str):
    with open(path, newline="") as f:
        lines = f.read().splitlines()
    if len(lines) < 3:
        return []
    rows = []
    for r in csv.DictReader(lines[2:]):
        try:
            t = float(r["elapsed"]) / 1e9
            fps = float(r["fps"])
            ft = float(r["frametime"])
        except (KeyError, TypeError, ValueError):
            continue
        rows.append({
            "t": t, "fps": fps, "ft": ft,
            "gt": _f(r, "gpu_temp"), "clk": _f(r, "gpu_core_clock"),
            "gp": _f(r, "gpu_power"), "ct": _f(r, "cpu_temp"),
        })
    return rows


def _f(row, key):
    try:
        return float(row[key])
    except (KeyError, TypeError, ValueError):
        return None


def pct(values, q):
    s = sorted(values)
    return s[min(len(s) - 1, int(q * len(s)))]


def summarize(path: str, lo: float, hi: float):
    rows = read(path)
    if not rows:
        return None
    span = rows[-1]["t"]
    win = [r for r in rows if lo <= r["t"] < hi]
    dead = [r for r in win if r["fps"] < 1.0]
    live = [r for r in win if r["fps"] >= 1.0]
    if len(live) < 10:
        return {"path": path, "span": span, "n": len(live), "note": "too few drawing samples"}
    ft = [r["ft"] for r in live]
    fps = [r["fps"] for r in live]
    p50 = st.median(ft)
    dur = live[-1]["t"] - live[0]["t"] or 1.0
    cov = lambda key: [r[key] for r in win if r[key] is not None]
    return {
        "path": path, "span": span, "window": (lo, hi), "n": len(live),
        "skipped": len(dead), "dur": dur,
        "fps_p50": st.median(fps), "fps_p25": pct(fps, 0.25), "fps_p10": pct(fps, 0.10),
        "ft_p50": p50, "ft_p95": pct(ft, 0.95), "ft_p99": pct(ft, 0.99), "ft_max": max(ft),
        "s_2x": sum(1 for x in ft if x > 2 * p50),
        "s_100": sum(1 for x in ft if x > 100.0),
        "s_200": sum(1 for x in ft if x > 200.0),
        "s_100_per_min": 60.0 * sum(1 for x in ft if x > 100.0) / dur,
        "gt_mean": st.mean(cov("gt")) if cov("gt") else None,
        "gt_max": max(cov("gt")) if cov("gt") else None,
        "clk_mean": st.mean(cov("clk")) if cov("clk") else None,
        "gp_mean": st.mean(cov("gp")) if cov("gp") else None,
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("csvs", nargs="+")
    ap.add_argument("--lo", type=float, default=0.0)
    ap.add_argument("--hi", type=float, default=1e9)
    a = ap.parse_args()

    files = []
    for pattern in a.csvs:
        files.extend(sorted(glob.glob(pattern)) or [pattern])

    print(f"window {a.lo:.1f}-{a.hi:.1f} s   (stutter = frametime above 2x the run's own"
          f" p50, and above 100/200 ms absolute)")
    hdr = (f"{'file':<44} {'n':>4} {'fps p50':>8} {'ft p50':>7} {'ft p95':>7} "
           f"{'ft p99':>7} {'ft max':>8} {'>2xp50':>6} {'>100ms':>6} {'>200ms':>6} "
           f"{'per min':>7} {'gpu C':>6} {'clk':>5}")
    print(hdr)
    rows = []
    for path in files:
        s = summarize(path, a.lo, a.hi)
        if s is None:
            print(f"{path[-44:]:<44} unreadable (no data rows)")
            continue
        rows.append(s)
        if "note" in s:
            print(f"{path[-44:]:<44} {s['n']:>4}  {s['note']} (span {s['span']:.0f} s)")
            continue
        name = path.split("/")[-1][:44]
        print(f"{name:<44} {s['n']:>4} {s['fps_p50']:>8.2f} {s['ft_p50']:>7.2f} "
              f"{s['ft_p95']:>7.2f} {s['ft_p99']:>7.2f} {s['ft_max']:>8.1f} "
              f"{s['s_2x']:>6} {s['s_100']:>6} {s['s_200']:>6} {s['s_100_per_min']:>7.1f} "
              f"{s['gt_mean']:>6.1f} {s['clk_mean']:>5.0f}")

    if len(rows) >= 2:
        print()
        print("reading the table: compare only rows with a similar gpu C and clk, and "
              "expect the p50 of equivalent builds to differ by up to 24-43 ms of "
              "frametime on this rig.  Stutter counts are the tail of that run's own "
              "distribution, so >100ms and per-minute are the columns to look at first.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
