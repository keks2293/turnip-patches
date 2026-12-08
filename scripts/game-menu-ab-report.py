#!/usr/bin/env python3
"""Menu-window report for a scripts/run-game-ab.sh series (protocol docs/analysis.md 13.0).

    scripts/game-menu-ab-report.py results/raw/<label> [...]

The window is by default `elapsed` 40-50 s from the game process start: the first 40 s are RE4's
fixed intro, the next 10 s are the 3D main menu, so every round reproduces the same scene without
scripted gameplay.  The metric is p25 of `fps`; the mean is dragged by the 0.3-4 s intro and load
frames that leak into the window edges.

**For RE4 on this unit, prefer `WIN=90:160`.** Measured on 2026-12-08 over four rounds of
results/raw/re4-lrz-ab (results/re4-lrz.log has the table): the 40-50 s window sits inside the
game's page-in storm - 40-76 k pages scanned in direct reclaim per round, allocstall 416-591, PSI
memory 3.6-6.1%, MemAvailable down to 456 MiB - while from 90 s to 160 s the same rounds scan
nothing, have PSI memory 0.00-0.04, keep MemAvailable above 1.2 GiB, and are in the same scene
(gpu_load 99-100%, clock 680 MHz with below_top 0.0%, p25 26.5 fps). The window is also five and a
half times tighter there: the widest same-side spread of one build is 0.11 fps at p25 and 0.05 fps
at the median, against 0.60 fps in the 40-50 s window.  A round is only as good as its cleanest
window, and the default is not it.

A round is reported with the three conditions that decide whether it means anything - the same way
a GPU microbenchmark round carries its clock state:

* SCENE.  The window has to contain the scene it claims to measure.  In the series of 2026-12-03
  five of eight rounds had 42-109 fps samples inside the 40-50 s window: the menu had not been
  reached yet and the window held the intro instead, which is how the same build produced p25 of
  26 and 83 fps.  Any sample well above the scene's own frame rate means the window is misplaced;
  `SCENE_MAX_FPS` sets the ceiling (40: the menu sits at 26 fps at the top clock) and
  `SCENE_SHARE` how many such samples are tolerated (5%).
* clock.  `gpu_core_clock`: the dominant value and the share below the top bin.  220..680 MHz on
  this unit, so a window mostly at 475 MHz is not comparable with one at 680 MHz.
* memory.  From the round's own sampler file (`<round>.system.csv`, `system.csv` if a series file is
  all there is): the minimum MemAvailable and mean PSI memory pressure inside the window, plus
  direct-reclaim pages scanned, major faults and swap in use.  RE4 needs 5.8-6.7 GiB of the 7.3 GiB
  this unit has (docs/analysis.md 13.1), so a window measured while the box was reclaiming measures
  reclaim, not the driver.

The mark is only "beyond the widest same-side spread", the rule scripts/rp-ab-summary.py uses: one
build on this host drifts by tens of percent between rounds (docs/analysis.md 15), so most deltas
are not results, and this says so rather than printing a number that looks like one.

Environment:
  WIN=40:50            window in seconds from game start
  MIN_N=10             drop rounds with fewer samples in the window
  SCENE_MAX_FPS=40     fps above which a sample is not the measured scene
  SCENE_SHARE=0.05     share of such samples that still counts as the scene
  AVAIL_MIN=500        MiB of MemAvailable below which the window is DIRTY
  PSI_MEM_MAX=5        mean PSI memory some (%) above which it is DIRTY
  PGSCAN_MAX=20000     pages scanned in direct reclaim inside the window (80 MiB)
  MAJFLT_MAX=2000      major faults inside the window
  KEEP_DIRTY=1         compare anyway, including DIRTY rounds (the verdict is still printed)
"""
import csv
import datetime
import os
import re
import statistics
import sys

ROUND_RE = re.compile(r"^(\d+)([a-z])\.csv$")


def info(path):
    out = {}
    try:
        for line in open(path, errors="replace"):
            if ":" in line:
                k, v = line.split(":", 1)
                out[k.strip()] = v.strip()
    except OSError:
        pass
    return out


def pctl(vals, q):
    if not vals:
        return float("nan")
    s = sorted(vals)
    idx = min(len(s) - 1, max(0, int(round(q * (len(s) - 1)))))
    return s[idx]


def mango_window(path, lo, hi, min_fps):
    """fps, frametime, gpu clock, gpu load, ram inside [lo, hi] seconds of game start."""
    lines = open(path, errors="replace").read().splitlines()
    rows = list(csv.DictReader(lines[2:]))  # MangoHud: two metadata rows, then the header
    got = {"fps": [], "ft": [], "clk": [], "load": [], "ram": [], "swap": []}
    for r in rows:
        try:
            t = float(r["elapsed"]) / 1e9  # nanoseconds in this build
            f = float(r["fps"])
        except (KeyError, TypeError, ValueError):
            continue
        if not (lo <= t <= hi) or f < min_fps:
            continue
        got["fps"].append(f)
        got["ft"].append(1000.0 / f if f else 0.0)
        for col, key in (("gpu_core_clock", "clk"), ("gpu_load", "load"),
                         ("ram_used", "ram"), ("swap_used", "swap")):
            try:
                got[key].append(float(r.get(col, "") or 0))
            except ValueError:
                pass
    return got


def sampler_rows(path):
    try:
        return list(csv.DictReader(open(path, errors="replace")))
    except OSError:
        return []


def mem_window(rows, start, lo, hi):
    """Memory state of one window, given the wall clock its round started at."""
    picked = []
    for r in rows:
        try:
            wall = float(r["wall"])
        except (TypeError, ValueError):
            continue
        if start is not None and not (start + lo <= wall <= start + hi):
            continue
        picked.append(r)
    if not picked:
        return None

    def nums(key):
        out = []
        for r in picked:
            try:
                out.append(float(r.get(key, 0) or 0))
            except ValueError:
                pass
        return out

    avail = nums("mem_avail_mib")
    psi = nums("psi_mem_some")
    if not avail:
        return None
    return {
        "avail_min": min(avail),
        "psi_mem": sum(psi) / len(psi) if psi else 0.0,
        "scan": int(sum(nums("d_pgscan_direct"))),
        "majflt": int(sum(nums("d_majflt"))),
        "pswpin": int(sum(nums("d_pswpin"))),
        "mhz": sum(nums("gpu_mhz")) / len(nums("gpu_mhz")) if nums("gpu_mhz") else 0.0,
    }


def started_ts(meta):
    try:
        return datetime.datetime.fromisoformat(meta.get("started", "")).timestamp()
    except ValueError:
        return None


def round_system(dirname, tag, started, series_rows):
    """The sampler rows of one round and the wall clock its `elapsed` counts from.

    The per-round file is exact: `game_seen` in it is when the sampler saw that round's process.
    With only a series file, the launch is picked as the span that begins just after the harness
    wrote `started` - good enough for a window of seconds, wrong if the rounds are not anchored.
    """
    per = os.path.join(dirname, tag + ".system.csv")
    if os.path.exists(per):
        rows = sampler_rows(per)
        seen = [float(r["game_seen"]) for r in rows
                if r.get("game_seen") not in (None, "", "0", "0.0")]
        rows.sort(key=lambda r: float(r.get("wall", 0) or 0))
        return rows, (min(seen) if seen else started), per
    return series_rows, started, None


def main(argv):
    dirs = [a for a in argv[1:] if not a.startswith("-")]
    if not dirs:
        print(__doc__)
        return 2
    lo, hi = (float(x) for x in os.environ.get("WIN", "40:50").split(":"))
    min_n = int(os.environ.get("MIN_N", "10"))
    scene_fps = float(os.environ.get("SCENE_MAX_FPS", "40"))
    scene_share = float(os.environ.get("SCENE_SHARE", "0.05"))
    avail_min = float(os.environ.get("AVAIL_MIN", "500"))
    psi_max = float(os.environ.get("PSI_MEM_MAX", "5"))
    scan_max = int(os.environ.get("PGSCAN_MAX", "20000"))
    majflt_max = int(os.environ.get("MAJFLT_MAX", "2000"))
    keep_dirty = os.environ.get("KEEP_DIRTY", "0") == "1"

    for d in dirs:
        series_csv = os.path.join(d, "system.csv")
        series_rows = sampler_rows(series_csv) if os.path.exists(series_csv) else []
        print("%s   window elapsed %g-%g s   scene ceiling %g fps   sampler: %s"
              % (d, lo, hi, scene_fps,
                 "series file only" if series_rows else "none"))

        rounds = []
        for name in os.listdir(d):
            m = ROUND_RE.match(name)
            if m:
                rounds.append((int(m.group(1)), m.group(2), name))
        rounds.sort()

        clean = {}
        for seqn, side, name in rounds:
            tag = "%d%s" % (seqn, side)
            meta = info(os.path.join(d, tag + ".info"))
            w = mango_window(os.path.join(d, name), lo, hi, 1.0)
            if len(w["fps"]) < min_n:
                print("  %s  DROPPED: %d samples in the window" % (tag, len(w["fps"])))
                continue
            rows, start, per_file = round_system(d, tag, started_ts(meta), series_rows)
            mem = mem_window(rows, start, lo, hi) if rows else None

            high = sum(1 for f in w["fps"] if f > scene_fps) / len(w["fps"])
            # Hard flags disqualify the round: they say the window is not the scene, or that the
            # machine was reclaiming during it.  "No sampler rows" is soft: the MangoHud file still
            # carries the clock, the GPU load and the system RAM, so the round is usable but is
            # marked as unproven about memory (that is how the series of 2026-12-03 mostly looks,
            # because the sampler was killed after the first round).
            flags, soft = [], []
            if high > scene_share:
                flags.append("scene(%d%%>%.0ffps)" % (round(100 * high), scene_fps))
            if mem is None:
                soft.append("no-memory-data")
            else:
                if mem["avail_min"] < avail_min:
                    flags.append("avail")
                if mem["psi_mem"] > psi_max:
                    flags.append("psi_mem")
                if mem["scan"] > scan_max:
                    flags.append("reclaim")
                if mem["majflt"] > majflt_max:
                    flags.append("majflt")

            top = max(w["clk"]) if w["clk"] else 0
            below = (100.0 * sum(1 for c in w["clk"] if c < top) / len(w["clk"])) if w["clk"] else 0.0
            print("  %s n=%-3d p25=%5.2f med=%5.2f p95ft=%6.1fms  >ceiling=%3.0f%%  gpu_load=%3.0f%%"
                  "  clk dom=%d below_top=%4.1f%%  mem min=%4.0fMiB psi=%4.1f%% scan=%-6d majflt=%-5d"
                  "  ram=%.2fGiB swap=%.2fGiB  so=%s%s"
                  % (tag, len(w["fps"]), pctl(w["fps"], 0.25), pctl(w["fps"], 0.5),
                     pctl(w["ft"], 0.95), 100 * high,
                     statistics.median(w["load"]) if w["load"] else float("nan"),
                     top, below,
                     mem["avail_min"] if mem else float("nan"),
                     mem["psi_mem"] if mem else float("nan"),
                     mem["scan"] if mem else -1, mem["majflt"] if mem else -1,
                     statistics.median(w["ram"]) if w["ram"] else float("nan"),
                     statistics.median(w["swap"]) if w["swap"] else float("nan"),
                     meta.get("so_sha256", "?")[:12],
                     "   DIRTY: " + ",".join(flags) if flags else
                     ("   clean (memory unproven: " + ",".join(soft) + ")" if soft else "   clean")))
            if flags and not keep_dirty:
                continue
            clean.setdefault(side, []).append((pctl(w["fps"], 0.25), pctl(w["fps"], 0.5), top))

        if len(clean) < 2:
            print("  no comparable pair: both sides need at least one clean round in the window"
                  " (see the DIRTY flags above)")
            continue
        (ka, va), (kb, vb) = sorted(clean.items())
        for metric, idx in (("p25", 0), ("median", 1)):
            a = [x[idx] for x in va]
            b = [x[idx] for x in vb]
            ma, mb = statistics.median(a), statistics.median(b)
            spread = max(max(a) - min(a), max(b) - min(b))
            delta = mb - ma
            print("  %s: %s=%5.2f (%s)  %s=%5.2f (%s)  delta %+.2f fps (%+.1f%%)%s"
                  "  widest same-side spread %.2f"
                  % (metric, ka, ma, "/".join("%.1f" % v for v in a), kb, mb,
                     "/".join("%.1f" % v for v in b), delta, 100.0 * delta / ma if ma else 0.0,
                     " *" if abs(delta) > spread else " ", spread))
        clka = sorted({x[2] for x in va})
        clkb = sorted({x[2] for x in vb})
        if clka != clkb:
            print("  note: the dominant clock differs between sides (%s vs %s MHz), so part of"
                  " the delta is the clock, not the driver" % (clka, clkb))
        print("  note: '*' means beyond the widest same-side spread; without it, the run-to-run"
              " drift of one build covers the delta and it is not a result")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
