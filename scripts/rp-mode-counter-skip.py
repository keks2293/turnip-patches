#!/usr/bin/env python3
"""Price the one static rule that can drop the samples counter, over every decision stream.

The bandwidth estimator measures mean_samples with a pair of CP_EVENT_WRITE7 per render pass
and reads it back after the batch.  With 0057/0058 shipped the comparison it feeds is

    sysmem = sp*px + D
    gmem   = markup * gp*px + D - coalesced + R
    R      = (tiles - 1) * draws * TILE_REPLAY_BANDWIDTH          (0056)
    choose SYSMEM iff  sp*px  <=  markup * gp*px - coalesced + R

D is on both sides, so it cancels, and coalesced is non-negative and only ever moves the
answer toward GMEM.  Therefore a pass with

    sp*px  >  markup * gp*px + R

answers GMEM for every value mean_samples can take, and the counter pair that exists to
measure it cannot change that pass's decision: it can be skipped.  This is the sound half of
the argument that results/rp-mode-feature.log sec. "no sound static bound" closed for the
other direction - nothing can be proved towards SYSMEM, because coalesced <= D grows with the
same counter.  The markup is scored in results/rp-mode-markup.log: it decides no measured
cell, so both markup values are reported here.

R is the interesting term, because it is charged per draw per extra tile while sp*px is
charged per pixel, so a pass rendering in more than one tile carries a term that grows with
the draw count.  This script prints, for every pass whose terms a diagnostic run recorded,
the two sides and which class it falls in, so the size of the skippable class is a number
rather than an argument, and the 170 ns per pair of results/rp-mode-small-rp.log sec. 6 can
be multiplied by it.

Usage:
  scripts/rp-mode-counter-skip.py            # every stream under results/raw/rp-bench
  scripts/rp-mode-counter-skip.py --quiet    # totals only
"""
import importlib.util
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("rmw", os.path.join(HERE, "rp-mode-rmw-rule.py"))
rmw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rmw)

TILE_REPLAY_BANDWIDTH = 2 << 20      # 0056, as shipped
PAIR_NS = 170                        # results/rp-mode-small-rp.log sec. 6, per counter pair
RAW = os.path.join(rmw.REPO, "results", "raw", "rp-bench")


def streams():
    """Every decision stream in the tree, with the draw count from the cell name or header.

    A stream is one run of the diagnostic driver; each `selecting` line inside it is one
    render pass identity, so a many-hash run contributes one entry per identity and a
    single-pass run contributes one.
    """
    for root, _dirs, files in os.walk(RAW):
        for name in sorted(files):
            if not name.endswith(".txt") and not name.endswith(".log"):
                continue
            path = os.path.join(root, name)
            try:
                text = open(path, errors="replace").read()
            except OSError:
                continue
            if "selecting " not in text or "vsc_tile_count" not in text:
                continue
            yield path, text


def passes(path, text):
    """(draws, tiles, sp, gp, pixels, mean_samples, printed_mode) per steady-state decision."""
    for m in re.finditer(r"selecting (SYSMEM|GMEM)\n\s*(.*)", text):
        mode, body = m.group(1), m.group(2)
        f = dict(re.findall(r"(\w+)=([0-9.]+)", body))
        if "mean_samples" not in f or "vsc_tile_count" not in f:
            continue
        w, h = re.search(r"render_areas\[0\]=(\d+)x(\d+)", body).groups()
        draws = re.search(r"-d(\d+)", os.path.basename(path))
        if draws is None:
            # The per-pass header is "<hash>: <drawcall_count> selecting <mode>".
            head = text[:m.start()].rsplit("\n", 1)[0]
            draws = re.search(r":\s*(\d+)\s*$", head)
        yield {
            "draws": int(draws.group(1)) if draws else 0,
            "tiles": int(float(f["vsc_tile_count"])),
            "sp": int(float(f["sysmem_bandwidth_per_pixel"])),
            "gp": int(float(f["gmem_bandwidth_per_pixel"])),
            "pixels": int(w) * int(h),
            "samples": int(float(f["mean_samples"])),
            "mode": mode,
        }


def classify(p, num, den):
    """'gmem' when the answer is GMEM whatever the counter says, else 'needs'."""
    s = p["sp"] * p["pixels"]
    charge = (p["tiles"] - 1) * p["draws"] * TILE_REPLAY_BANDWIDTH if p["tiles"] > 1 else 0
    return ("gmem" if s > num * p["gp"] * p["pixels"] // den + charge else "needs"), s, charge


def main():
    quiet = "--quiet" in sys.argv
    tot = {}
    n = 0
    single = 0
    for path, text in streams():
        for p in passes(path, text):
            if p["samples"] <= 0:
                continue          # the blind frames are not a steady state
            n += 1
            if p["tiles"] <= 1:
                single += 1
            for num, den in ((11, 10), (1, 1)):
                cls, s, charge = classify(p, num, den)
                k = ("%d/%d" % (num, den), cls)
                t = tot.setdefault(k, [0, 0, 0])
                t[0] += 1
                t[1] += s
                t[2] += charge
            if not quiet:
                cls11, s, charge = classify(p, 11, 10)
                cls1, _, _ = classify(p, 1, 1)
                print("%-46s tiles=%-3d draws=%-3d sp=%-3d gp=%-3d px=%-10d S=%-11d R=%-11d %-5s -> %-5s %s" % (
                    os.path.relpath(path, RAW)[:46], p["tiles"], p["draws"], p["sp"], p["gp"],
                    p["pixels"], s, charge, p["mode"], cls11,
                    "" if cls1 == cls11 else "widened to %s at markup 1" % cls1))
    print()
    print("steady-state decisions read: %d (%d of them in a single tile, where the tile-replay"
          " charge is zero by definition)" % (n, single))
    print("%-8s %-9s %9s %14s %14s %10s" % ("markup", "class", "passes", "mean S", "mean R",
                                            "at 170 ns"))
    for key in sorted(tot):
        num_den, cls = key
        c, ssum, rsum = tot[key]
        print("%-8s %-9s %4d/%-4d %14d %14d %7.1f us" % (
            num_den, cls, c, n, ssum // c if c else 0, rsum // c if c else 0,
            c * PAIR_NS / 1000.0))
    print()
    print("The saving is the count of class=gmem times the 170 ns a pair costs per decided")
    print("pass; it is a whole-frame saving only for a client that records that many passes")
    print("per frame, so read it together with the per-frame pass count, not on its own.")


if __name__ == "__main__":
    main()
