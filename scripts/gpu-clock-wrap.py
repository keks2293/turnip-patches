#!/usr/bin/env python3
"""Run one command and record which GPU clock state it ran at.

Wraps a benchmark run with two reads of

    /sys/class/devfreq/<gpu>/trans_stat

(the cumulative milliseconds the GPU has spent in each frequency state) and a
5 ms poll of cur_freq, and prints one machine-readable line afterwards:

    gpu_clock dominant_mhz=680 top_mhz=680 below_top_pct=0.74 min_mhz=680 p05_mhz=680 seen_mhz=220,680 ms=220:12,680:58

That line is what makes a gpu_ns number interpretable on this host: the devfreq
governor is `simple_ondemand` with a 50 us polling interval and the A740 here can
be set between 220 MHz and 680 MHz, a factor 3.09.  gpu_ns is GPU time, so a run
whose dominant state was 475 MHz is ~1.4x a run at 680 MHz with the same commands
(measured: scripts/clock-attribution.py, and docs/a740-code-audit-2026-12-01.md
12.6).  Without this line a low-clock run is indistinguishable from a driver
regression.

The GPU node is found by globbing /sys/class/devfreq for a device whose name
contains "gpu"; override with DEVFREQ=/sys/class/devfreq/<node>.  If no node is
readable the script still runs the command and prints gpu_clock unavailable=1, so
measurement never stops working because instrumentation did.

below_top_pct matters more than dominant_mhz: the dominant state is the mode of the
distribution, so a run that spent 15% of its time at 475 MHz still reports dominant
680 while its gpu_ns is pulled up by a few percent - the size of the effects measured
in this repository.  Note the converse limit too, from the run in
docs/a740-code-audit-2026-12-01.md 12.18: it read +18% with dominant 680 / top 680 /
0.47% below top, because the difference was real (the driver had changed mode), not a
clock artefact.  A clean clock line licenses a gpu_ns comparison; it does not explain
one, which is why scripts/rp-profiled-lock-report.py reads the distribution as well and
gates comparisons on --max-below.
"""

import glob
import os
import re
import subprocess
import sys
import threading
import time

POLL_S = 0.005


def find_node():
    node = os.environ.get("DEVFREQ")
    if node and os.path.isdir(node):
        return node
    for path in sorted(glob.glob("/sys/class/devfreq/*")):
        try:
            with open(os.path.join(path, "name")) as f:
                if "gpu" in f.read().lower():
                    return path
        except OSError:
            continue
    for path in sorted(glob.glob("/sys/class/devfreq/*")):
        if re.search(r"gpu", path):
            return path
    return None


def state_ms(node):
    """{freq_hz: cumulative ms in that state} from the last column of the
    transition matrix.  The row of the current state carries a '*', so the
    frequency comes from the row label."""
    out = {}
    with open(os.path.join(node, "trans_stat")) as f:
        for line in f:
            hit = re.match(r"^\*?\s*(\d+):\s+([\d ]+)\s+(\d+)\s*$", line)
            if hit:
                out[int(hit.group(1))] = int(hit.group(3))
    return out


def main():
    argv = sys.argv[1:]
    if not argv:
        print("usage: gpu-clock-wrap.py <command> [args...]", file=sys.stderr)
        return 2
    node = find_node()
    if node is None:
        subprocess.run(argv)
        print("gpu_clock unavailable=1")
        return 0

    stop = threading.Event()
    seen = []

    def poll():
        while not stop.is_set():
            try:
                with open(os.path.join(node, "cur_freq")) as f:
                    seen.append(int(f.read().strip()))
            except OSError:
                stop.set()
                return
            time.sleep(POLL_S)

    before = state_ms(node)
    th = threading.Thread(target=poll, daemon=True)
    th.start()
    try:
        rc = subprocess.run(argv).returncode
    finally:
        stop.set()
        th.join(timeout=1.0)
    after = state_ms(node)

    delta = {f: after.get(f, 0) - before.get(f, 0) for f in after}
    delta = {f: v for f, v in delta.items() if v > 0}
    if not delta:
        # A run can finish inside one polling window; then there is no new time
        # in any state and the honest answer is "unknown", not the idle state.
        print("gpu_clock dominant_mhz=? top_mhz=%d seen_mhz=%s ms=none" % (
            max(after) // 1000000,
            ",".join(str(s // 1000000) for s in sorted(set(seen)))))
        return rc
    dominant = max(delta, key=lambda f: delta[f])
    top = max(after)
    total = sum(delta.values())
    below = total - delta.get(top, 0)
    # The share of the run spent below the top state is the number a gpu_ns
    # comparison should be gated on. dominant_mhz alone is not enough: a run that
    # sat at 680 MHz for 85% of its time and at 475 MHz for 15% still reports
    # dominant 680, and its gpu_ns is pulled up by roughly the difference of the
    # two states weighted by that 15%, which is a few percent - the size of the
    # effects measured here (measured: a shape-0 round with dominant 680 read
    # +3.1% against a same-arm spread of 1.1%, docs/a740-code-audit-2026-12-01.md
    # 12.18). The polls give the same picture from a second source.
    p05 = sorted(seen)[int(0.05 * (len(seen) - 1))] if seen else 0
    print("gpu_clock dominant_mhz=%d top_mhz=%d below_top_pct=%.2f min_mhz=%d p05_mhz=%d "
          "seen_mhz=%s ms=%s" % (
        dominant // 1000000,
        top // 1000000,
        100.0 * below / total,
        min(seen) // 1000000 if seen else 0,
        p05 // 1000000,
        ",".join(str(s // 1000000) for s in sorted(set(seen))),
        ",".join(f"{f // 1000000}:{v}" for f, v in sorted(delta.items()))))
    return rc


if __name__ == "__main__":
    sys.exit(main())
