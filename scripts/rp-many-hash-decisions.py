#!/usr/bin/env python3
"""What the bandwidth estimator decides for each renderpass identity in shape 5, cycle by cycle.

Shape 5 records RP_HASHES distinct renderpasses per command buffer (see the header of
tests/a740-rp-bench.c).  The autotuner decides each of them on its own, keyed by a hash of
the attachment image ids, the extent and the load/store flags, so a shape-5 run under the
diagnostic build (out/mode-replay-diag-k2m, whose at_log_bandwidth_h lines are compiled in)
prints one decision per renderpass per cycle with every term of the model.

This script turns that stream into a table: one row per cell of the grid, with the cell's
kind (depth-tested or blended), the tile count the driver computed, and, per cycle, the
samples term the model saw and the mode it chose.  It answers three questions nothing else
here can: does a renderpass's mode move between frames, what feeds the per-draw term
(`mean_samples`), and does the answer depend on which mode the pass is already in.

Usage:
  scripts/rp-many-hash-decisions.py                       # default env, 6 cycles
  ENVNAME='TU_AUTOTUNE_FLAGS=tile_replay' scripts/rp-many-hash-decisions.py
  DIAG_ICD=/path/icd.json CYCLES=20 RP_HASHES=16 scripts/rp-many-hash-decisions.py

Read-only with respect to the repository; it runs the probe and parses stderr.
"""
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIAG = os.environ.get(
    "DIAG_ICD", os.path.join(REPO, "out/mode-replay-diag-k2m/freedreno_icd.hostout.json"))
BIN = os.environ.get("RP_BIN", "/var/home/armada/opencode/build/a740-rp-bench")
CYCLES = int(os.environ.get("CYCLES", "6"))
HASHES = int(os.environ.get("RP_HASHES", "16"))
ENVNAME = os.environ.get("ENVNAME", "")

# The grid, mirrored from many_cell() in tests/a740-rp-bench.c.
AREAS = [(640, 512), (1280, 720), (1600, 900), (1920, 1080)]
DRAWS = [4, 8, 16, 32]


def cell_of(i):
    a, d = i // 4, i % 4
    return AREAS[a], DRAWS[d], ("blend" if (a + d) % 2 else "depth")


DEC_RE = re.compile(r"autotune-bw ([0-9a-f]+): (\d+) selecting (\w+)")
TERM_RE = re.compile(
    r"mean_samples=([\d.]+).*?total_draw_call_bandwidth=(\d+), render_areas\[0\]=(\d+)x(\d+).*?"
    r"sysmem_bandwidth=(\d+), gmem_bandwidth=(\d+), vsc_tile_count=(\d+)")


def run(env_extra, cycles, hashes):
    env = dict(os.environ)
    env["VK_DRIVER_FILES"] = DIAG
    env["RP_SHAPE"] = "5"
    env["RP_CYCLES"] = str(cycles)
    env["RP_HASHES"] = str(hashes)
    for word in env_extra.split():
        k, _, v = word.partition("=")
        env[k] = v
    p = subprocess.run([BIN], env=env, capture_output=True, text=True)
    entries = []
    pending = None
    for line in p.stderr.splitlines():
        m = DEC_RE.search(line)
        if m:
            if pending:
                entries.append(pending)
            pending = {"hash": m.group(1), "draws": int(m.group(2)), "mode": m.group(3)}
            continue
        t = TERM_RE.search(line)
        if t and pending is not None:
            pending.update(
                samples=float(t.group(1)), draw_bw=int(t.group(2)),
                area=(int(t.group(3)), int(t.group(4))),
                sysmem_bw=int(t.group(5)), gmem_bw=int(t.group(6)),
                tiles=int(t.group(7)))
            entries.append(pending)
            pending = None
    if pending:
        entries.append(pending)
    return entries


def split_cycles(entries):
    """A cycle is one sweep of the distinct hashes; a repeated hash starts the next one."""
    cycles, seen = [], set()
    cur = {}
    for e in entries:
        if e["hash"] in seen:
            cycles.append(cur)
            cur, seen = {}, set()
        cur[e["hash"]] = e
        seen.add(e["hash"])
    if cur:
        cycles.append(cur)
    return cycles


def main():
    if not os.path.exists(DIAG):
        sys.exit(f"diagnostic ICD missing: {DIAG}")
    entries = run(ENVNAME, CYCLES, HASHES)
    if not entries:
        sys.exit("no autotune-bw lines: is this the diagnostic ICD, and is RP_SHAPE=5?")
    cycles = split_cycles(entries)

    print(f"diag={os.path.basename(os.path.dirname(DIAG))} env='{ENVNAME}' "
          f"hashes={HASHES} cycles_parsed={len(cycles)}")
    print()
    print("  cell (area, draws, kind)        tiles* | per cycle: samples -> mode")
    print("                                   (* tile count of the last cycle: in SYSMEM the")
    print("                                    driver computes a tiling config it does not use)")

    # Cells in grid order: identify them by (area, draws) of the last cycle's entries -
    # the tile count is only meaningful in the state the pass ends up in, and in SYSMEM the
    # driver computes a tiling config it does not use.
    first = cycles[-1]
    order = []
    for i in range(HASHES):
        area, draws, kind = cell_of(i)
        for h, e in first.items():
            if e["area"] == area and e["draws"] == draws:
                order.append((h, area, draws, kind, e["tiles"]))
                break
    # Two cells share (area, draws)? No: the grid is a product and each pair appears once.
    for h, area, draws, kind, tiles in order:
        trail = []
        for c in cycles:
            e = c.get(h)
            if e is None:
                trail.append("      -     ")
            else:
                s = e["samples"]
                trail.append(f"{s / 1e6:7.2f}M {e['mode'][:2]}")
        print(f"  {area[0]:4d}x{area[1]:<4d} d={draws:<2d} {kind:<5s} | {tiles:5d} | "
              + " ".join(trail))

    modes = [set(e["mode"] for e in c.values()) for c in cycles]
    per_cell_flip = sum(
        1 for h, *_ in order
        if len({c[h]["mode"] for c in cycles if h in c}) > 1)
    sysmem_first = sum(1 for e in cycles[0].values() if e["mode"] == "SYSMEM")
    gmem_last = sum(1 for e in cycles[-1].values() if e["mode"] == "SYSMEM")
    zero_samples = sum(1 for e in cycles[-1].values() if e["samples"] == 0)
    print()
    print(f"  cycle 1: {sysmem_first}/{len(cycles[0])} SYSMEM;  last cycle: "
          f"{gmem_last}/{len(cycles[-1])} SYSMEM, {zero_samples} with mean_samples=0")
    print(f"  cells whose mode changed between cycles: {per_cell_flip}")
    print(f"  distinct mode sets per cycle: {[sorted(m) for m in modes]}")


if __name__ == "__main__":
    main()
