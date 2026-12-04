#!/usr/bin/env python3
"""Sample the system-side reasons a frame can stall, next to a game run.

    scripts/stall-cause-sampler.py --out results/raw/<label>/system.csv [--hz 10]

MangoHud says how long a frame took; it cannot say why.  On this handheld the three
mechanisms that produce a multi-hundred-millisecond frame are all outside the driver's
per-tile work:

  * direct reclaim / compaction - the box has 7.3 GiB and RE4 plus Proton fills it, so
    the allocating thread runs reclaim itself (pgscan_direct, allocstall, PSI memory);
  * swap-in - major faults of the game process (a page fault that hits the SD card is
    tens of milliseconds by itself);
  * the GPU leaving its operating point - devfreq cur_freq (the menu runs clamped at
    680 MHz, and a 220 MHz idle gap looks like a hitch if you only read fps).

Everything is a DELTA over the sampling interval (plus PSI's own stall microseconds), so
the CSV can be lined up against frametime spikes by wall clock.  The time a process
matched by --match is first seen is recorded in `game_seen`, which anchors MangoHud's
`elapsed` (its zero is the game process start) to this file, and `game_round` numbers
those launches: an A/B series starts the game once per round, so `game_round` is what
tells two rounds of one series apart.  Until 2026-12-03 the anchor was sticky - every
round after the first was lined up against round 1's launch.

These are also the columns that decide whether a round is usable at all: a window with
psi_mem_some above a few percent, nonzero pgscan_direct/allocstall or a large d_majflt
sum was measured while the box was swapping, whatever the fps then says
(docs/a740-code-audit-2026-12-01.md 12.30).

Read-only: /proc/pressure, /proc/vmstat, /proc/meminfo, /sys/class/devfreq, thermal
zones, /proc/<pid>/stat.  10 Hz costs well under one percent of a core.
"""
from __future__ import annotations

import argparse
import os
import sys
import time

VMSTAT = ("pgscan_direct", "pgscan_kswapd", "allocstall_normal", "allocstall_movable",
          "compact_stall", "compact_fail", "pswpin", "pswpout", "pgmajfault")
MEMINFO = ("MemAvailable", "SwapTotal", "SwapFree")

COLS = ["wall", "game_seen", "game_round", "psi_cpu_some", "psi_cpu_full", "psi_mem_some",
        "psi_mem_full", "psi_io_some", "psi_io_full", "d_mem_stall_us",
        "d_io_stall_us", "gpu_mhz", "gpu_min_mhz", "gpu_max_mhz", "t_gpu", "t_cpu",
        "mem_avail_mib", "swap_used_mib"] + [f"d_{k}" for k in VMSTAT] + \
       ["majflt", "d_majflt", "pids"]


def read_pressure(path: str) -> tuple[float, float, int, int]:
    """Return (some_avg10, full_avg10, some_total_us, full_total_us) of one PSI file."""
    some_avg10 = full_avg10 = 0.0
    some_total = full_total = 0
    try:
        with open(path) as f:
            for line in f:
                key, _, rest = line.partition(" ")
                fields = dict(
                    (k, float(v)) for k, v in (kv.split("=", 1) for kv in rest.split())
                )
                if key == "some":
                    some_avg10, some_total = fields.get("avg10", 0.0), fields.get("total", 0.0)
                elif key == "full":
                    full_avg10, full_total = fields.get("avg10", 0.0), fields.get("total", 0.0)
    except OSError:
        pass
    return some_avg10, full_avg10, int(some_total), int(full_total)


def read_kv(path: str, wanted, scale=1) -> dict:
    """Read `key: value` (meminfo) or `key value` (vmstat) pairs, keys without colon."""
    out = {}
    try:
        with open(path) as f:
            for line in f:
                key, _, val = line.partition(" ")
                key = key.rstrip(":")
                if key in wanted:
                    num = int(val.split()[0])
                    out[key] = num // scale if scale > 1 else num
    except OSError:
        pass
    return out


def find_pids(match: str):
    """Pids whose command line contains `match`.

    Our own tooling is excluded: a shell or grep that mentions `--match re4.exe` names the
    game without being the game, and would anchor `game_seen` to the sampler's own start -
    which silently moves every spike attribution by the launch time.
    """
    pids = []
    me = os.getpid()
    for entry in os.listdir("/proc"):
        if not entry.isdigit() or int(entry) == me:
            continue
        try:
            with open(f"/proc/{entry}/cmdline", "rb") as f:
                cmd = f.read().replace(b"\0", b" ").decode("utf-8", "replace")
        except OSError:
            continue
        if match in cmd and "stall-cause-sampler" not in cmd:
            pids.append(int(entry))
    return pids


def majflt_for(pids) -> int:
    total = 0
    for pid in pids:
        try:
            with open(f"/proc/{pid}/stat") as f:
                fields = f.read().rpartition(")")[2].split()
            total += int(fields[9])  # majflt, counted after the comm field
        except (OSError, IndexError, ValueError):
            pass
    return total


def temps() -> tuple[float, float]:
    out = []
    for zone in sorted(os.listdir("/sys/class/thermal")) if os.path.isdir("/sys/class/thermal") else []:
        if not zone.startswith("thermal_zone"):
            continue
        try:
            with open(f"/sys/class/thermal/{zone}/temp") as f:
                raw = int(f.read().strip()) / 1000
            with open(f"/sys/class/thermal/{zone}/type") as f:
                kind = f.read().strip()
        except (OSError, ValueError):
            continue
        out.append((kind, raw))
    gpu = next((t for k, t in out if "gpu" in k.lower()), 0.0)
    cpu = max((t for k, t in out if "cpu" in k.lower() or k.lower().startswith("cpu")),
              default=max([t for _, t in out], default=0.0))
    return gpu, cpu


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--match", default="re4.exe",
                    help="substring of the game command line to track for major faults")
    ap.add_argument("--hz", type=float, default=10.0)
    ap.add_argument("--gpu", default="/sys/class/devfreq/3d00000.gpu")
    ap.add_argument("--seconds", type=float, default=0.0, help="0 = run until killed")
    a = ap.parse_args()

    period = 1.0 / a.hz
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    prev = None
    seen_game = 0.0
    round_no = 0

    with open(a.out, "w") as f:
        f.write(",".join(COLS) + "\n")
        start = time.time()
        while True:
            now = time.time()
            if a.seconds and now - start > a.seconds:
                break
            pids = find_pids(a.match)
            if pids and not seen_game:
                # A new game lifetime gets its own anchor.  An A/B series launches the game once
                # per round; the anchor used to be sticky, so rounds 2..n were lined up against
                # round 1's launch and their spike attribution was meaningless.
                round_no += 1
                seen_game = now
            elif not pids:
                seen_game = 0.0
            vs = read_kv("/proc/vmstat", set(VMSTAT))
            mi = read_kv("/proc/meminfo", set(MEMINFO), scale=1024)
            pc, fc, pt, ft = read_pressure("/proc/pressure/cpu")
            pm, fm, mt, mft = read_pressure("/proc/pressure/memory")
            pio, fio, it, ift = read_pressure("/proc/pressure/io")
            mj = majflt_for(pids)
            row = {
                "wall": round(now, 3), "game_seen": round(seen_game, 3),
                "game_round": round_no,
                "psi_cpu_some": pc, "psi_cpu_full": fc,
                "psi_mem_some": pm, "psi_mem_full": fm,
                "psi_io_some": pio, "psi_io_full": fio,
                "d_mem_stall_us": max(0, mt - (prev["mt"] if prev else mt)),
                "d_io_stall_us": max(0, it - (prev["it"] if prev else it)),
                "majflt": mj, "d_majflt": max(0, mj - (prev["mj"] if prev else mj)),
                "pids": len(pids),
            }
            for key in VMSTAT:
                row[f"d_{key}"] = max(0, vs.get(key, 0) - (prev.get(key, 0) if prev else 0))
            for name, path in (("gpu_khz", f"{a.gpu}/cur_freq"), ("gpu_busy", f"{a.gpu}/transient_stat")):
                try:
                    with open(path) as fh:
                        row[name] = fh.read().strip()
                except OSError:
                    row[name] = 0
            row["t_gpu"], row["t_cpu"] = temps()
            # devfreq reports kHz; the column is MHz because that is what reads next to
            # MangoHud's gpu_core_clock.  (The column used to be named gpu_mhz while nothing ever
            # wrote it, so every sample came out 0.)
            try:
                row["gpu_mhz"] = int(row["gpu_khz"]) / 1000.0
            except (TypeError, ValueError):
                row["gpu_mhz"] = 0.0
            row["mem_avail_mib"] = mi.get("MemAvailable", 0)
            row["swap_used_mib"] = max(0, mi.get("SwapTotal", 0) - mi.get("SwapFree", 0))
            f.write(",".join(str(row.get(c, 0)) for c in COLS) + "\n")
            f.flush()
            prev = dict(vs)
            prev.update({"mt": mt, "it": it, "mj": mj})
            sleep = period - (time.time() - now)
            if sleep > 0:
                time.sleep(sleep)
    return 0


if __name__ == "__main__":
    sys.exit(main())
