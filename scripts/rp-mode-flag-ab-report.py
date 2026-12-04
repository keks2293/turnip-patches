#!/usr/bin/env python3
"""Report a same-driver A/B that changes only TU_AUTOTUNE_FLAGS.

scripts/run-rp-bench-ab.sh alternates two arms of the same .so, which is how a rule
behind a mod_flag is measured: the arms differ by one environment name, so anything the
flag does not decide is the same code path and lands inside the run-to-run spread.

Each cell is a directory of per-run logs, one per arm per round, as written by
scripts/run-rp-bench-ab.sh (arm_env= names the arm, gpu_ns median= is the per-cycle
median, gpu_clock dominant_mhz= and top_mhz= say what the GPU was clocked at).

A delta is only reported as an effect when it is larger than the widest spread of the
runs of one arm, and the runs whose dominant clock was below the top clock are counted:
a difference measured while one arm was clocked down is not a difference.

Usage:
    scripts/rp-mode-flag-ab-report.py DIR [DIR ...]
    scripts/rp-mode-flag-ab-report.py --off no_rmw_coalesce --on rmw_coalesce DIRS/*
    scripts/rp-mode-flag-ab-report.py --metric cpu_ns DIRS/*   # record CPU instead
"""
import os
import re
import statistics
import sys

OFF = "no_"          # arm whose env contains this is the baseline
ON = "rmw_coalesce"  # arm whose env contains this is the candidate
METRIC = "gpu_ns"    # the per-cycle median to compare; cpu_ns measures the record path


def cell(dirpath):
    """Median gpu_ns per arm, the widest same-arm spread, and the clock state.

    Arms are named by their env (one .so, the flag the only difference) or, when both arms
    carry the same env because they differ by ICD, by the file name run-rp-bench-ab.sh gives
    them: r<N>-baseline.log and r<N>-candidate.log.
    """
    runs = {}
    below_top = 0
    nruns = 0
    for name in sorted(os.listdir(dirpath)):
        if not name.endswith(".log"):
            continue
        text = open(os.path.join(dirpath, name), errors="replace").read()
        med = re.search(r"^%s\s+median=(\d+)" % METRIC, text, re.M)
        arm = re.search(r"^arm_env=(.*)$", text, re.M)
        if not med or not arm:
            continue
        env = arm.group(1)
        arm_name = "off" if OFF in env else ("on" if ON in env else None)
        if arm_name is None:
            lower = name.lower()
            arm_name = "off" if "baseline" in lower else ("on" if "candidate" in lower else None)
        if arm_name is None:
            continue
        runs.setdefault(arm_name, []).append(int(med.group(1)))
        dom = re.search(r"^gpu_clock dominant_mhz=(\d+|\?)", text, re.M)
        top = re.search(r"top_mhz=(\d+)", text)
        if dom and top:
            nruns += 1
            if (int(dom.group(1)) if dom.group(1) != "?" else 0) != int(top.group(1)):
                below_top += 1
    if "off" not in runs or "on" not in runs:
        return None
    off, on = statistics.median(runs["off"]), statistics.median(runs["on"])
    spread = max(max(v) - min(v) for v in runs.values())
    return {"off": off, "on": on, "n": (len(runs["off"]), len(runs["on"])),
            "spread": spread, "below_top": below_top, "nruns": nruns}


def main():
    args = sys.argv[1:]
    for flag, var in (("--off", "OFF"), ("--on", "ON"), ("--metric", "METRIC")):
        if flag in args:
            i = args.index(flag)
            globals()[var] = args[i + 1]
            del args[i:i + 2]
    dirs = args
    if not dirs:
        print(__doc__)
        return
    print("off is the baseline arm, on the candidate arm (one .so and a flag, or two builds;")
    print("the arms are told apart by arm_env= and, failing that, by the file name).  The metric")
    print("is %s; delta is on-off per cycle and floor the widest spread between runs of one"
          % METRIC)
    print("arm, so a delta inside it is not an effect; clk counts runs whose dominant GPU clock")
    print("was below the top clock.\n")
    print("%-26s %10s %10s %11s %8s %6s %8s %5s" % (
        "cell", "off", "on", "delta", "delta %", "floor", "verdict", "clk"))
    effects = 0
    for d in dirs:
        c = cell(d)
        if c is None:
            print("%-26s incomplete (need both arms)" % os.path.basename(d))
            continue
        delta = c["on"] - c["off"]
        effect = abs(delta) > c["spread"]
        effects += 1 if effect else 0
        print("%-26s %10d %10d %+11d %+7.1f%% %6d %8s %d/%-3d" % (
            os.path.basename(d), c["off"], c["on"], delta,
            100.0 * delta / c["off"], c["spread"],
            "EFFECT" if effect else "same", c["below_top"], c["nruns"]))
    print("\n%d of %d cells move beyond their own run-to-run spread." % (effects, len(dirs)))


if __name__ == "__main__":
    main()
