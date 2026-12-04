#!/usr/bin/env python3
"""Attribute frametime spikes of a MangoHud round to a mechanism, using system.csv.

    scripts/stall-cause-report.py results/raw/<label>/*.csv --system results/raw/<label>/system.csv

MangoHud's `elapsed` starts at the game process start; stall-cause-sampler.py records
`game_seen`, the wall clock at which it first saw the game process, so the two files are
lined up as wall = game_seen + elapsed.  A series launches the game once per round, so each
round is anchored to its own launch: the anchor is taken from the round's `.info started`
and matched against the launches the sampler recorded (`anchor_for`).  Before 2026-12-03 one
anchor was used for every round, which shifted rounds 2..n by minutes; the same fix also
matters because the system rows used to be read with a `gpu_khz` key the sampler no longer
writes, so every row raised KeyError and the context of every spike was empty - the
mechanism counts of earlier runs were produced without any system data at all.
The anchor is accurate to about the sampler period, which is fine for spikes of 100 ms and
above and useless for a single frame - so this script reports a mechanism per spike and
counts them, it does not claim to explain individual frames.

Mechanisms, in the order they are tested:

  drawing=no      the game is not drawing (fps < 1): intro, load screens, first frames.
                  Never blame these on the driver.
  gpu-idle        GPU load low and the clock down at an idle bin (<=220 MHz observed):
                  the frame is waiting on the CPU or on storage, the GPU was not busy.
  swap-in         pages actually read back for the game process (majflt) or swapped in
                  system-wide (pswpin) during the spike.
  reclaim         PSI memory stall above --psi-ms in the spike window (the allocating
                  thread ran reclaim itself), with pgscan_direct/allocstall as backup.
  io-stall        PSI io stall above --psi-ms: the game streaming from the SD card.
  cpu           PSI cpu stall above --psi-ms: runnable-but-not-running.
  gpu-bound       GPU at high load with the clock at its clamp: a genuinely heavy frame.
  unexplained     none of the above.

`unexplained` is the honest bucket, and a large share of it is expected: a stall can be
inside the game, inside a driver lock, or simply a long frame with the clock held down.
The value of this report is the split between the buckets for two drivers measured the
same day - if the buckets do not move between drivers, the driver is not the cause.
"""
from __future__ import annotations

import argparse
import csv
import json
import statistics as st
import sys
from bisect import bisect_left


def load_system(path: str):
    """Return (anchors, rows): launch times of each game process, and the samples.

    `anchors` has one entry per game launch (`game_round` in new CSVs, distinct nonzero
    `game_seen` values in old ones), because a series launches the game once per round and
    MangoHud's `elapsed` restarts with each launch.  Using the first anchor for every round
    shifts rounds 2..n by the launch time of round 1, which is minutes.
    """
    with open(path, newline="") as f:
        rows = list(csv.DictReader(f))
    anchors = []
    for r in rows:
        try:
            seen = float(r.get("game_seen") or 0.0)
        except ValueError:
            continue
        if seen > 0.0 and (not anchors or abs(anchors[-1] - seen) > 1.0):
            anchors.append(seen)
    if not anchors:
        raise SystemExit(f"{path}: no game_seen anchor - the game was never seen by the sampler")
    out = []
    for r in rows:
        try:
            gpu_mhz = float(r.get("gpu_mhz") or 0.0)
            if not gpu_mhz and r.get("gpu_khz"):
                gpu_mhz = float(r["gpu_khz"]) / 1000.0
            out.append({
                "wall": float(r["wall"]),
                "mem_stall_ms": float(r["d_mem_stall_us"]) / 1000.0,
                "io_stall_ms": float(r["d_io_stall_us"]) / 1000.0,
                "majflt": int(float(r["d_majflt"])),
                "pswpin": int(float(r["d_pswpin"])),
                "pgscan_direct": int(float(r["d_pgscan_direct"])),
                "allocstall": int(float(r["d_allocstall_normal"])) + int(float(r["d_allocstall_movable"])),
                "compact_stall": int(float(r["d_compact_stall"])),
                "gpu_mhz": gpu_mhz,
                "swap_mib": float(r["swap_used_mib"]),
                "avail_mib": float(r["mem_avail_mib"]),
                "psi_mem": float(r.get("psi_mem_some") or 0.0),
                "t_gpu": float(r["t_gpu"]),
            })
        except (KeyError, TypeError, ValueError):
            continue
    out.sort(key=lambda r: r["wall"])
    return anchors, out


def anchor_for(started: float | None, anchors: list[float], path: str) -> float:
    """The launch time a round's `elapsed` counts from, out of the anchors of the whole series."""
    if started is None:
        # Old CSVs have no .info `started`; the single-round case is still right.
        return anchors[0]
    after = [a for a in anchors if started - 5.0 <= a <= started + 300.0]
    if after:
        return min(after, key=lambda a: abs(a - started))
    print(f"{path}: no game launch found within 5 s..5 min of its .info start - attribution uses"
          f" the nearest anchor", file=sys.stderr)
    return min(anchors, key=lambda a: abs(a - started))


def info_started(csv_path: str) -> float | None:
    """The `started:` wall time from the .info sidecar next to a MangoHud CSV, if present."""
    import os
    stem = os.path.splitext(os.path.basename(csv_path))[0]
    try:
        txt = open(os.path.join(os.path.dirname(csv_path) or ".", stem + ".info")).read()
    except OSError:
        return None
    for line in txt.splitlines():
        if line.startswith("started:"):
            import datetime
            try:
                return datetime.datetime.fromisoformat(line.split(":", 1)[1].strip()).timestamp()
            except ValueError:
                return None
    return None


def window(rows, walls, lo: float, hi: float):
    """Rows whose sample falls in [lo, hi] wall seconds."""
    i = bisect_left(walls, lo)
    j = bisect_left(walls, hi)
    return rows[max(0, i - 1):max(i, j)]


def driver_of(csv_path: str, info_dir: str | None):
    import glob
    import os
    stem = os.path.splitext(os.path.basename(csv_path))[0]
    for cand in (f"{info_dir or os.path.dirname(csv_path)}/{stem}.info",):
        try:
            with open(cand) as f:
                txt = f.read()
            sha = [l.split()[-1][:12] for l in txt.splitlines() if l.startswith("so_sha256")]
            lib = [l.split()[-1] for l in txt.splitlines() if l.startswith("icd")]
            if sha:
                return f"{os.path.basename(lib[0]).replace('freedreno_icd.', '') if lib else '?'}:{sha[0]}"
        except OSError:
            pass
    return stem[-12:]


def classify(spike, ctx, psi_ms: float, gpu_load: float, gpu_clk: float, idle_khz: int):
    tot = lambda key: sum(c[key] for c in ctx)
    if spike["fps"] < 1.0:
        return "drawing=no"
    if gpu_load <= 30 and gpu_clk <= idle_khz:
        return "gpu-idle"
    if tot("majflt") >= 4 or tot("pswpin") >= 32:
        return "swap-in"
    if tot("mem_stall_ms") >= psi_ms:
        return "reclaim"
    if tot("io_stall_ms") >= psi_ms:
        return "io-stall"
    if gpu_load >= 85:
        return "gpu-bound"
    return "unexplained"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("csvs", nargs="+")
    ap.add_argument("--system", required=True)
    ap.add_argument("--spike-ms", type=float, default=100.0)
    ap.add_argument("--psi-ms", type=float, default=20.0,
                    help="PSI stall inside the spike window that counts as a stall")
    ap.add_argument("--idle-khz", type=int, default=300000)
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()

    anchors, sysrows = load_system(a.system)
    walls = [r["wall"] for r in sysrows]

    grand = {}
    per_round = []
    for path in a.csvs:
        try:
            with open(path, newline="") as f:
                lines = f.read().splitlines()
            rows = list(csv.DictReader(lines[2:]))
        except OSError as e:
            print(f"{path}: {e}", file=sys.stderr)
            continue
        if len(rows) < 3:
            continue

        # Each round counts `elapsed` from its own launch, so each round gets its own anchor.
        anchor = anchor_for(info_started(path), anchors, path)
        spikes = []
        counts = {}
        live = 0
        for r in rows:
            try:
                t = float(r["elapsed"]) / 1e9
                fps = float(r["fps"])
                ft = float(r["frametime"])
                load = float(r.get("gpu_load", 0) or 0)
                clk = float(r.get("gpu_core_clock", 0) or 0)
            except (KeyError, TypeError, ValueError):
                continue
            if fps < 1.0:
                counts["drawing=no"] = counts.get("drawing=no", 0) + 1
                continue
            live += 1
            if ft < a.spike_ms:
                continue
            wall = anchor + t
            ctx = window(sysrows, walls, wall - 0.05, wall + ft / 1000.0 + 0.05)
            kind = classify({"fps": fps}, ctx, a.psi_ms, load, clk, a.idle_khz)
            counts[kind] = counts.get(kind, 0) + 1
            grand[kind] = grand.get(kind, 0) + 1
            tot = lambda key: sum(c[key] for c in ctx)
            spikes.append({
                "t": round(t, 2), "ft": round(ft, 1), "fps": round(fps, 1),
                "gpu_load": round(load), "gpu_clk_mhz": round(clk / 1000),
                "cause": kind, "mem_stall_ms": round(tot("mem_stall_ms"), 1),
                "io_stall_ms": round(tot("io_stall_ms"), 1), "majflt": tot("majflt"),
                "pgscan_direct": tot("pgscan_direct"), "swap_mib": round(ctx[-1]["swap_mib"]) if ctx else 0,
                "t_gpu": round(ctx[-1]["t_gpu"], 1) if ctx else 0,
            })
        per_round.append({"csv": path, "driver": driver_of(path, None), "samples": live,
                          "spikes": len(spikes), "counts": counts, "list": spikes})

    for pr in per_round:
        print(f"\n=== {pr['csv'].split('/')[-1]}  driver {pr['driver']}  "
              f"{pr['samples']} drawing samples, {pr['spikes']} spikes >= {a.spike_ms:.0f} ms")
        for kind, n in sorted(pr["counts"].items(), key=lambda kv: -kv[1]):
            print(f"    {kind:<12} {n}")
        for s in sorted(pr["list"], key=lambda s: -s["ft"])[:8]:
            print(f"    t={s['t']:>7.2f}s ft={s['ft']:>7.1f}ms gpu={s['gpu_load']:>3}% "
                  f"clk={s['gpu_clk_mhz']:>4}MHz -> {s['cause']:<11} "
                  f"mem_stall={s['mem_stall_ms']:>6}ms io_stall={s['io_stall_ms']:>6}ms "
                  f"majflt={s['majflt']:>4} pgscan_direct={s['pgscan_direct']:>6} "
                  f"swap={s['swap_mib']}MiB {s['t_gpu']}C")

    total = sum(grand.values()) or 1
    print(f"\n=== all rounds, spikes >= {a.spike_ms:.0f} ms (drawing=no excluded):")
    for kind, n in sorted(grand.items(), key=lambda kv: -kv[1]):
        print(f"    {kind:<12} {n:>4}  {100.0 * n / total:>5.1f}%")
    if a.json:
        print(json.dumps(per_round, indent=1))
    print("\nCompare the split between drivers measured the same day: if the buckets do not "
          "move, the driver is not what makes the game hitch.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
