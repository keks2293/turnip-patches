#!/usr/bin/env python3
"""Summarise ABBA runs of a740-rp-bench, clock-clean runs only.

scripts/run-rp-bench-ab.sh prints its own summary, but over every run it made: the devfreq
governor sometimes holds a run at an intermediate clock and then the printed median mixes
680 MHz runs with 475 MHz ones, which is a 1.4x artefact, not an effect.  This script drops
the runs whose dominant clock state is not the top state the machine reached (the same rule
the map and the crossover grids use) and then reports, per arm:

  n/clean  how many runs were used out of how many were on disk
  gpu_ns   median of the GPU time per cycle
  spread   max - median of that same set - the noise floor of the arm
  delta    candidate minus baseline, marked '*' only when it exceeds the wider spread

The rule that follows from the mark: a delta without '*' is not a result.

Usage: scripts/rp-ab-summary.py results/raw/rp-bench/<pair> [...]
"""
import os
import re
import statistics
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

GPU_RE = re.compile(r"^gpu_ns\s+median=(\d+)", re.M)
CPU_RE = re.compile(r"^cpu_ns\s+median=(\d+)", re.M)
ARM_RE = re.compile(r"^arm_env=(.*)$", re.M)
DOM_RE = re.compile(r"^gpu_clock .*dominant_mhz=(\d+|\?)", re.M)
TOP_RE = re.compile(r"top_mhz=(\d+)")


def one_run(path):
    text = open(path, errors="replace").read()
    gpu, arm = GPU_RE.search(text), ARM_RE.search(text)
    if not gpu or not arm:
        return None
    dom = DOM_RE.search(text)
    top = TOP_RE.search(text)
    dv = int(dom.group(1)) if dom and dom.group(1) != "?" else None
    tv = int(top.group(1)) if top else None
    cpu = CPU_RE.search(text)
    return {
        "arm": arm.group(1).strip(),
        "gpu": int(gpu.group(1)),
        "cpu": int(cpu.group(1)) if cpu else None,
        "clean": dv is not None and dv == tv,
        "mhz": dv if dv is not None else 0,
    }


def summarise(pair_dir):
    runs = []
    for name in sorted(os.listdir(pair_dir)):
        if name.endswith(".log"):
            r = one_run(os.path.join(pair_dir, name))
            if r:
                # An A/B of two builds with the same environment has the same arm_env on
                # both arms; the file name is what says which arm a run belongs to.
                role = name.rsplit("-", 1)[-1][:-len(".log")]
                r["role"] = role if role in ("baseline", "candidate") else ""
                runs.append(r)
    arms = {}
    for r in runs:
        arms.setdefault(r["arm"], []).append(r)
    if len(arms) == 1:
        split = {}
        for r in runs:
            split[(r["arm"] + (" [" + r["role"] + "]" if r["role"] else ""))] = split.get(
                r["arm"] + (" [" + r["role"] + "]" if r["role"] else ""), []) + [r]
        arms = split
    if len(arms) != 2:
        return None, "arms found: %s" % sorted(arms)

    out = []
    # The baseline arm is the one whose runs are the rN-baseline.log files; alphabetical
    # order of the env string would be an accident.
    def order_key(key):
        return (0 if any(r["role"] == "baseline" for r in arms[key]) else 1, key)

    for arm in sorted(arms, key=order_key):
        rs = arms[arm]
        clean = [r for r in rs if r["clean"]]
        use = clean if clean else rs
        vals = sorted(r["gpu"] for r in use)
        med = statistics.median(vals)
        out.append({
            "arm": arm,
            "n": len(use),
            "n_all": len(rs),
            "gpu": med,
            "cpu": int(statistics.median([r["cpu"] for r in use if r["cpu"]])) if any(
                r["cpu"] for r in use) else None,
            "spread": max(vals) - min(vals) if len(vals) > 1 else 0,
            "mhz": sorted({r["mhz"] for r in use}),
        })
    return out, None


def main():
    dirs = sys.argv[1:]
    if not dirs:
        sys.exit(__doc__)
    for d in dirs:
        path = d if os.path.isabs(d) else os.path.join(REPO, d)
        if not os.path.isdir(path):
            print("!! %s: no such directory" % d)
            continue
        arms, err = summarise(path)
        print(os.path.relpath(path, REPO))
        if err:
            print("   %s" % err)
            continue
        for a in arms:
            print("   %-52s %d/%d clean %3sMHz  gpu %9d  spread %7d  cpu %9s" % (
                a["arm"], a["n"], a["n_all"], "/".join(str(m) for m in a["mhz"]),
                a["gpu"], a["spread"], a["cpu"] if a["cpu"] else "-"))
        base, cand = arms
        floor = max(base["spread"], cand["spread"])
        delta = cand["gpu"] - base["gpu"]
        print("   delta %s %+9d ns (%+6.1f%%)   noise floor %d   %.0fx the floor" % (
            "*" if abs(delta) > floor else " ", delta, delta / base["gpu"] * 100.0, floor,
            abs(delta) / floor if floor else float("inf")))
        if base["cpu"] and cand["cpu"]:
            print("   cpu     %+9d ns (%+6.1f%%)" % (
                cand["cpu"] - base["cpu"], (cand["cpu"] - base["cpu"]) / base["cpu"] * 100.0))
        print()


main()
