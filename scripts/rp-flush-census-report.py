#!/usr/bin/env python3
"""Turn the 0027 flush census of the renderpass vehicle into packets per frame.

scripts/rp-flush-census.sh records two runs per configuration, 1 cycle and 6 cycles.  The
first cycle of this probe is not representative - it contains shader and pipeline uploads
and the first submission - so what a frame costs is the difference divided by the five
extra cycles:

    per_frame(line) = (count in the 6-cycle log - count in the 1-cycle log) / 5

Reported per configuration and mode: every emitted WFI (wfi_emit, with the driver's own
site name and the kind of wait) and every request that became a wait
(wfi_census reason=...).  A line that appears in the 1-cycle log only is setup and is
listed separately, never as a per-frame cost.

Read the modes against each other: the same draws and the same pixels, rendered in GMEM or
in SYSMEM.  Whatever scales with that choice is overhead the tiled path pays, and the
vehicle's own gpu_ns of the same two modes is in results/rp-mode-map.log.

Usage: scripts/rp-flush-census-report.py [results/raw/rp-bench/flush-census]
"""
import os
import re
import sys
from collections import Counter

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINE_RE = re.compile(r"^TU: (wfi_emit|wfi_census)\s+(.*)$", re.M)


def counts(path):
    out = Counter()
    if not os.path.exists(path):
        return out
    for kind, rest in LINE_RE.findall(open(path, errors="replace").read()):
        out["%s %s" % (kind, rest.strip())] += 1
    return out


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        REPO, "results", "raw", "rp-bench", "flush-census")
    if not os.path.isabs(root):
        root = os.path.join(REPO, root)
    if not os.path.isdir(root):
        sys.exit("no such directory: %s" % root)

    configs = {}
    for name in os.listdir(root):
        m = re.match(r"^(s\d+-\w+)-c(\d+)\.log$", name)
        if m:
            configs.setdefault(m.group(1), {})[int(m.group(2))] = counts(
                os.path.join(root, name))

    for cfg in sorted(configs):
        runs = configs[cfg]
        if 1 not in runs or 6 not in runs:
            print("%s: needs both -c1 and -c6 logs" % cfg)
            continue
        n = 6 - 1
        per = Counter()
        for line, c in runs[6].items():
            base = runs[1].get(line, 0)
            if c - base:
                per[line] = (c - base) / float(n)
        setup = {line: c for line, c in runs[1].items() if line not in per}
        print("=" * 96)
        print("%s: %s emitted waits and %s requests per frame, marginal" % (
            cfg,
            "%.1f" % sum(v for k, v in per.items() if k.startswith("wfi_emit")),
            "%.1f" % sum(v for k, v in per.items() if k.startswith("wfi_census"))))
        for line, v in sorted(per.items(), key=lambda kv: (-kv[1], kv[0])):
            print("   %7.2f/frame  %s" % (v, line))
        if setup:
            print("   (setup only, not counted: %s lines)" % ", ".join(
                sorted(setup)[:3]) + (" ..." if len(setup) > 3 else ""))
    print("""
kind= is what the driver asked the CP for: wfi is CP_WAIT_MEM_WRITES, wait_for_br waits
for the binning renderer, slice_fence is the a7xx per-region fence.  reason= is why
tu_flush_for_stage() decided a wait was needed at all; promote-src-all-invalidate means a
barrier whose source stage resolved to none is promoted to the binning renderer because a
pending invalidate has to be waited for, and reverse-*-wfi means an access order that runs
backwards through the pipeline.""")


main()
