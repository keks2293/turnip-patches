#!/usr/bin/env python3
"""Does the render-mode decision move between frames once the counter has arrived?

The estimator answers per render pass identity, keyed by a hash of the attachments, the extent
and the load/store flags, and it answers from a history that lives across command buffers.
Two consequences are worth knowing and neither was measured:

  - if the answer flips between frames of the same pass, the client pays both modes plus the
    re-binning and attachment re-load each flip costs, and a hysteresis (keep the previous mode
    unless the margin exceeds X%) would be worth measuring;
  - if the answer never moves after the samples counter arrives, the two-frame blindness of
    results/rp-mode-markup.log is the whole story and hysteresis has no prize at all.

This walks every diagnostic decision stream in results/raw/rp-bench, groups the decisions by
(file, render pass hash) - keying by hash alone merges different runs of the same pass and
manufactures flips that never happened, which is the first thing this script got wrong - and
counts mode changes inside the steady part of each stream, the frames after the counter arrived
(mean_samples > 0 for the first time).

It also reports how many decisions sit within 1% of the model's own crossover, because those
are the ones a small change in the counter could move if the counter were noisy: a large count
there means the estimator is running close to its sign boundary, which is the precondition for
hysteresis to matter.

Usage: scripts/rp-mode-stability-census.py [--margin 1.0]
"""
import glob
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RAW = os.path.join(REPO, "results", "raw", "rp-bench")
TILE_REPLAY_BANDWIDTH = 2 << 20       # 0056, as shipped
HEAD = re.compile(r"autotune-bw ([0-9a-f]{16}): (\d+) selecting (SYSMEM|GMEM)")
FIELDS = re.compile(r"(\w+)=([0-9.]+)")


def streams():
    """(path, hash) -> list of (mode, terms) in the order the driver decided them."""
    out = {}
    for pattern in ("diag/*.log", "mode-replay*/*.log", "*/*.txt", "*/*.log"):
        for path in sorted(glob.glob(os.path.join(RAW, pattern))):
            try:
                text = open(path, errors="replace").read()
            except OSError:
                continue
            if "autotune-bw" not in text:
                continue
            blocks = re.split(r"(?=autotune-bw )", text)
            for b in blocks:
                m = HEAD.match(b)
                if not m:
                    continue
                _h, _draws, mode = m.groups()
                f = dict(FIELDS.findall(b))
                if "mean_samples" not in f:
                    continue
                # The diagnostic prints render_areas[0]=WxH, which FIELDS cannot match because
                # its value is not a number.  One pixel count per decision, layers included in
                # neither - the same approximation scripts/rp-mode-rmw-rule.py scores with.
                a = re.search(r"render_areas\[0\]=(\d+)x(\d+)", b)
                if a is None:
                    continue
                f["_px"] = int(a.group(1)) * int(a.group(2))
                f["_draws"] = int(m.group(2))
                out.setdefault((path, m.group(1)), []).append((mode, f))
    return out


def main():
    margin_pct = 1.0
    if "--margin" in sys.argv:
        margin_pct = float(sys.argv[sys.argv.index("--margin") + 1])
    st = streams()
    dist = {}
    near = 0
    decided = 0
    blind = 0
    worst = []
    for (path, h), seq in st.items():
        # The blind frames are the warm-up, not a steady state: mean_samples is 0 there and
        # the first arrival legitimately changes the answer.
        first = next((i for i, (_m, f) in enumerate(seq) if float(f["mean_samples"]) > 0), None)
        if first is None:
            continue
        blind += first
        decided += len(seq) - first
        steady = [m for m, _f in seq[first:]]
        changes = sum(1 for a, b in zip(steady, steady[1:]) if a != b)
        dist[changes] = dist.get(changes, 0) + 1
        if changes:
            worst.append((changes, os.path.relpath(path, RAW), h, steady))
        for mode, f in seq[first:]:
            if "vsc_tile_count" not in f:
                continue
            px = f["_px"]
            s = int(float(f["sysmem_bandwidth_per_pixel"])) * px
            tiles = int(float(f["vsc_tile_count"]))
            charge = (tiles - 1) * f["_draws"] * TILE_REPLAY_BANDWIDTH if tiles > 1 else 0
            g = 11 * int(float(f["gmem_bandwidth_per_pixel"])) * px // 10 + charge
            if g and abs(s - g) * 100.0 <= margin_pct * max(s, g):
                near += 1
    n = sum(dist.values())
    print("render pass streams with a steady state: %d" % n)
    print("mode changes inside the steady part:     %s" % dict(sorted(dist.items())))
    print("decisions counted steady-state:          %d (plus %d blind warm-up decisions)" %
          (decided, blind))
    print("decisions within %s%% of the model crossover: %d" % (margin_pct, near))
    print()
    print("A change count of 0 everywhere means the estimator converges and stays: the mode a")
    print("pass gets after the counter arrives is the mode it keeps, so hysteresis on the")
    print("decision has nothing to damp.  Any non-zero count is a thrash candidate and is")
    print("listed below.")
    for changes, path, h, steady in sorted(worst, reverse=True):
        print("  %d changes  %s %s  %s" % (changes, path, h, " ".join(m[:2] for m in steady)))


if __name__ == "__main__":
    main()
