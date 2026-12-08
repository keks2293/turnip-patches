#!/usr/bin/env python3
"""Is the second GPU-time mode of a740-rp-bench the GPU clock?

The vehicle shows runs of identical source and identical environment landing at
two or three clearly different gpu_ns levels (results/rp-bench-vehicle.log,
section [1], and docs/a740-code-audit-2026-12-01.md 12.6, where the mechanism is
recorded as unidentified).  The host exposes the GPU as a devfreq device:

    /sys/class/devfreq/3d00000.gpu/{cur_freq,trans_stat,available_frequencies}

with 220 MHz .. 680 MHz, so the extreme ratio available to the hardware is 3.09.
The ratios between the observed levels are 2.9 and 1.5, which is in that range.

This script runs the probe several times, samples cur_freq while each run is in
flight, and takes the difference of trans_stat (microseconds spent at each
frequency) across each run.  It prints one row per run: gpu_ns median, the
frequency levels the GPU was seen at, and the share of GPU time accounted for at
each level.  If the slow runs are the low-frequency runs, the second mode is a
power state and not a driver property, and every A/B on this host has to say
which frequency it was measured at.

Nothing here writes to sysfs. Pinning min_freq used to look like a root-only move;
it is not - the file is group-writable for wheel, which the measuring user is in.
That is scripts/gpu-clock-pin.sh's job, and this script stays read-only so a
measurement of the governor's effect does not change the governor.
"""

import os
import re
import statistics
import subprocess
import sys
import threading
import time

DEVFREQ = "/sys/class/devfreq/3d00000.gpu"
ICD = os.environ.get(
    "ICD",
    "/var/home/armada/opencode/turnip-patches/out/sparse-tiled-guard/"
    "freedreno_icd.hostout.json")
BIN = os.environ.get("RP_BIN", "/var/home/armada/opencode/build/a740-rp-bench")
RUNS = int(os.environ.get("RUNS", "10"))

stop = threading.Event()
samples = []


def sampler(period_s):
    while not stop.is_set():
        try:
            with open(os.path.join(DEVFREQ, "cur_freq")) as f:
                samples.append(int(f.read().strip()))
        except OSError:
            pass
        time.sleep(period_s)


def trans_stat():
    """{freq_hz: milliseconds in that state since boot}, from the last column of
    the transition matrix in trans_stat.  The row of the current state is marked
    with '*', which is why the frequency has to come from the row label and not
    from the column header."""
    out = {}
    with open(os.path.join(DEVFREQ, "trans_stat")) as f:
        for line in f:
            hit = re.match(r"^\*?\s*(\d+):\s+([\d ]+)\s+(\d+)\s*$", line)
            if hit:
                out[int(hit.group(1))] = int(hit.group(3))
    return out


def main():
    if not os.path.isdir(DEVFREQ):
        print(f"no devfreq node at {DEVFREQ}", file=sys.stderr)
        return 1
    env = dict(os.environ)
    env.pop("VK_DRIVER_FILES", None)
    env.pop("VK_ICD_FILENAMES", None)
    env["VK_DRIVER_FILES"] = ICD
    env["VK_ICD_FILENAMES"] = ICD

    print(f"available frequencies: "
          f"{open(os.path.join(DEVFREQ, 'available_frequencies')).read().strip()} Hz")
    print(f"governor: {open(os.path.join(DEVFREQ, 'governor')).read().strip()}"
          f"   polling_interval:"
          f" {open(os.path.join(DEVFREQ, 'polling_interval')).read().strip()} us")
    print("")
    print(f"{'run':>4} {'gpu_ns med':>11} {'seen at (MHz)':>22} "
          f"{'time in state during run, % of total':>38}")
    rows = []
    for i in range(1, RUNS + 1):
        before = trans_stat()
        del samples[:]
        stop.clear()
        th = threading.Thread(target=sampler, args=(0.005,), daemon=True)
        th.start()
        t0 = time.monotonic()
        p = subprocess.run([BIN], env=env, capture_output=True, text=True)
        wall = time.monotonic() - t0
        stop.set()
        th.join()
        after = trans_stat()
        hit = re.search(r"^gpu_ns\s+median=(\d+)", p.stdout, re.M)
        if not hit:
            print(f"{i:>4} probe failed: {p.stdout[:60]} {p.stderr[:120]}")
            continue
        gpu = int(hit.group(1))
        seen = sorted({s // 1000000 for s in samples})
        delta = {f: after.get(f, 0) - before.get(f, 0) for f in after}
        total = sum(v for v in delta.values() if v > 0)
        parts = ", ".join(f"{f // 1000000} MHz {v / total * 100:.0f}%"
                          for f, v in sorted(delta.items()) if v > 0)
        dominant = max(delta, key=lambda f: delta[f]) if total else 0
        rows.append((gpu, seen, dominant, wall))
        print(f"{i:>4} {gpu:>11} {','.join(str(m) for m in seen):>22} {parts}")

    if len(rows) >= 2:
        print("")
        print("The state the GPU spent most of the run in, against gpu_ns:")
        print("")
        by_state = {}
        for gpu, seen, dom, wall in rows:
            by_state.setdefault(dom, []).append(gpu)
        for dom in sorted(by_state, reverse=True):
            vals = sorted(by_state[dom])
            print(f"        {dom / 1000000:>5.0f} MHz  {len(vals):>2} runs   "
                  f"{', '.join(str(v) for v in vals)}")
        med = statistics.median(r[0] for r in rows)
        print(f"\n      median {med:.0f} ns; slowest/fastest ratio "
              f"{max(r[0] for r in rows) / min(r[0] for r in rows):.2f}; the")
        print(f"      clock ratio this GPU can be set to is 680/220 = {680 / 220:.2f}.")
        fast_state = max(by_state)
        if fast_state and len(by_state[fast_state]) > 1:
            slow_states = [d for d in by_state if d < fast_state]
            if slow_states:
                slow_med = statistics.median(
                    [v for d in slow_states for v in by_state[d]])
                fast_med = statistics.median(by_state[fast_state])
                print(f"      Runs whose dominant state was below "
                      f"{fast_state / 1000000:.0f} MHz are "
                      f"{slow_med / fast_med:.2f}x the gpu_ns of the runs at "
                      f"{fast_state / 1000000:.0f} MHz.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
