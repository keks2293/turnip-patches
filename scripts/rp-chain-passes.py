#!/usr/bin/env python3
"""Which pass of the five-pass chain the tile-replay charge flips, and when.

The chain (RP_SHAPE=0/1) is five renderpasses that sample each other's output.  The
estimator decides each pass on its own, so a whole-chain number says nothing about which
decision moved.  The diagnostic build prints one bandwidth line per tuned pass, tagged
with a hash of the pass's parameters: same attachments, same draw count, same area means
same hash, so the prints collapse to one row per distinct pass signature.

For each pass it reports what the uncharged model thinks (the difference between the two
totals, positive meaning the model prefers GMEM) and the coefficient at which the
tile-replay charge overtakes that difference:

    k_flip = (sysmem_bandwidth - gmem_bandwidth) / ((vsc_tile_count - 1) * draws)

Two runs of this script at different coefficients, next to the ABBA totals of the same two
builds, attribute the whole-chain delta to specific passes.  Measured this way: at
k = 1.0e6 the G-buffer pass flips and the chain does not move (-0.2%); at k = 2.1e6 the
depth-only shadow pass flips too and the chain drops 24.7% onto its forced-SYSMEM time.

Passes with fewer than five draws are not in the output at all: ignore_small_rp returns
SYSMEM before the estimator runs, so the lighting pass (4 draws) and the tonemap pass
(1 draw) are SYSMEM in every build.

Usage: scripts/rp-chain-passes.py [results/raw/rp-bench/tile-counts-k2m ...]
"""
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

PRINT_RE = re.compile(r"autotune-bw ([0-9a-f]+): (\d+) selecting (\w+)\n\s*(.*)")

# The five passes of tests/a740-rp-bench.c, identified by what the bandwidth model can
# see: the per-pixel byte counts are an attribute of the attachments, the draw count an
# attribute of the pass.  (draws, sysmem_bytes_per_pixel, gmem_bytes_per_pixel)
PASSES = {
    (8, 4, 4): "1 depth-only shadow (CLEAR+STORE, no colour)",
    (8, 0, 8): "2 shadow with empty fragment stage (LOAD+STORE)",
    (8, 20, 20): "3 G-buffer (4 colour + depth)",
    (4, 4, 8): "4 lighting (4 draws, early SYSMEM return)",
    (1, 4, 4): "5 tonemap (1 draw, early SYSMEM return)",
}


def passes_of(path):
    """-> {hash: dict} keeping the last print per hash (steady state)."""
    out = {}
    text = open(path, errors="replace").read().replace("\n   ", "\n")
    for m in PRINT_RE.finditer(text):
        h, draws, mode, rest = m.groups()

        def num(key):
            g = re.search(key + r"=(\d+)", rest)
            return int(g.group(1)) if g else None

        charge = num("tile_replay_bandwidth") or 0
        sys_pp = num("sysmem_bandwidth_per_pixel")
        gmem_pp = num("gmem_bandwidth_per_pixel")
        out[h[:8]] = {
            "draws": int(draws),
            "mode": mode,
            "tiles": num("vsc_tile_count"),
            "sysmem_bw": num("sysmem_bandwidth") - 0,
            "gmem_bw": num("gmem_bandwidth") - charge,
            "charge": charge,
            "name": PASSES.get((int(draws), sys_pp, gmem_pp),
                               "unidentified (%s draws, %s/%s B per pixel)"
                               % (draws, sys_pp, gmem_pp)),
        }
    return out


def main():
    dirs = sys.argv[1:] or [os.path.join(REPO, "results", "raw", "rp-bench", "tile-counts")]
    trees = []
    for d in dirs:
        if not os.path.isabs(d):
            d = os.path.join(REPO, d)
        if not os.path.isdir(d):
            sys.exit("no such directory: %s" % d)
        trees.append(d)

    for tree in trees:
        print("=" * 100)
        print("%s" % os.path.relpath(tree, REPO))
        for shape in (0, 1):
            path = os.path.join(tree, "s%d-chain.txt" % shape)
            if not os.path.exists(path):
                continue
            print("\nshape %d (%s)" % (shape, "single view" if shape == 0 else "multiview"))
            print("%-46s %6s %6s %12s %12s %8s %9s  %s" % (
                "pass", "draws", "tiles", "gap sysmem-", "charge", "model", "k_flip", "now"))
            for p in sorted(passes_of(path).values(), key=lambda p: p["name"]):
                gap = p["sysmem_bw"] - p["gmem_bw"]
                denom = max((p["tiles"] or 1) - 1, 0) * p["draws"]
                k_flip = gap / denom if denom and gap > 0 else None
                now = p["mode"] if p["charge"] else "no charge"
                print("%-46s %6d %6s %12.3g %12.3g %8s %9s  %s" % (
                    p["name"][:46], p["draws"], p["tiles"], gap, p["charge"],
                    "GMEM" if gap > 0 else "SYSMEM",
                    "%.3g" % k_flip if k_flip else "-", now))

    if len(trees) > 1:
        print("\n" + "=" * 100)
        print("Decisions that differ between these trees - that is where the measured")
        print("whole-chain delta comes from.")
        base = None
        for tree in trees:
            label = os.path.relpath(tree, REPO)
            rows = {}
            for shape in (0, 1):
                path = os.path.join(tree, "s%d-chain.txt" % shape)
                if os.path.exists(path):
                    for h, p in passes_of(path).items():
                        rows[(shape, p["name"])] = p["mode"]
            if base is None:
                base, base_label = rows, label
            else:
                for key in sorted(set(base) | set(rows)):
                    if base.get(key) != rows.get(key):
                        print("  shape %d  %-42s %s -> %s   (%s -> %s)" % (
                            key[0], key[1], base.get(key), rows.get(key),
                            os.path.basename(base_label), os.path.basename(label)))


main()
