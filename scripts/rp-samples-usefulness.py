#!/usr/bin/env python3
"""Score how often the per-pass samples counter can change an answer.

Why this exists.  With the BANDWIDTH algorithm the samples counter is enabled for
every render pass of every frame (`config_t::update_metric_flags()`), and deciding a
pass is what makes the driver emit the pair of `CP_EVENT_WRITE7` that feeds it.  The
model uses that counter through one term, so for some passes the counter cannot change
the mode no matter what it reads, and for those the pair is pure cost.

The arithmetic, from `bandwidth_algo::get_optimal_mode`.  With D the draw traffic, C
the coalesced read-modify-write credit, S and G the per-pixel terms times pixels and TR
the tile-replay charge:

  credit arm (GMEM_RMW_COALESCE, the default)
      sysmem = S + D          gmem = 1.1 G + D - C + TR
      SYSMEM <=> S <= 1.1 G + TR - C
      D cancels, C >= 0, so the counter can only move SYSMEM to GMEM.  A pass that is
      already GMEM without the counter stays GMEM with it: the counter is useless there.
  discount arm (the pre-0057 `/10`, kept for the logs that were taken before it)
      sysmem = S + D          gmem = 1.1 G + D/10 + TR
      SYSMEM <=> S <= 1.1 G + TR - 0.9 D
      Again a larger counter value can only push towards GMEM, so blind-GMEM is final.

Both arms give the same rule, stated without the counter value:

      useless  <=>  S > 1.1 G + TR

Which is readable from the driver's own printed line.  With the printed S, G and pixels,
`1.1 G + TR` is reconstructed rather than read out of `gmem_bandwidth`, because that
field already carries the draw traffic and the credit of the frame it was printed for.

The second thing reported is how long a decision takes to stop moving: the logs are in
record order, so for each render pass identity the index of the last mode change tells
how many frames a "stop sampling once stable" rule would have to wait.  It is the
ceiling of that rule, measured on data nobody collected for it.

Usage:
  scripts/rp-samples-usefulness.py [dir ...]     # default: the decision-log dirs
Each file is a captured stderr of `tests/a740-rp-bench` with the autotune log on.
"""

import pathlib
import re
import sys
from collections import defaultdict

RE_DECIDE = re.compile(
    r"autotune-bw (?P<hash>[0-9a-f]+): (?P<draws>\d+) selecting (?P<mode>GMEM|SYSMEM)"
)
# Each value is a complete pattern with the number in group 1.  The two totals need a
# lookahead so they do not match their own `_per_pixel` sibling earlier on the line.
RE_FIELD = {
    "mean_samples": re.compile(r"mean_samples=(\d+)"),
    "drawcall_bw": re.compile(r"total_draw_call_bandwidth=(\d+)"),
    "sysmem_pp": re.compile(r"sysmem_bandwidth_per_pixel=(\d+)"),
    "gmem_pp": re.compile(r"gmem_bandwidth_per_pixel=(\d+)"),
    "sysmem_bw": re.compile(r"sysmem_bandwidth(?!_per_pixel)=(\d+)"),
    "gmem_bw": re.compile(r"gmem_bandwidth(?!_per_pixel)=(\d+)"),
    "tiles": re.compile(r"vsc_tile_count=(\d+)"),
    "tile_replay": re.compile(r"tile_replay_bandwidth=(\d+)"),
    "coalesced": re.compile(r"coalesced_rmw_bandwidth=(\d+)"),
}
RE_AREA = re.compile(r"render_areas\[0\]=(\d+)x(\d+)")

DEFAULT_DIRS = [
    "results/raw/rp-bench/map-decisions",
    "results/raw/rp-bench/tile-counts",
    "results/raw/rp-bench/feature-decisions",
]


def decisions(path: pathlib.Path):
    """Yield one dict per deciding render pass, in record order."""
    pending = None
    for line in path.read_text(errors="replace").splitlines():
        m = RE_DECIDE.search(line)
        if m:
            pending = m.groupdict()
            continue
        if pending is None or "sysmem_bandwidth" not in line:
            continue
        d = pending
        pending = None
        for key, rx in RE_FIELD.items():
            f = rx.search(line)
            d[key] = int(f.group(1)) if f else None
        area = RE_AREA.search(line)
        d["pixels"] = int(area.group(1)) * int(area.group(2)) if area else None
        yield d


def blind_gmem_margin(d):
    """S / (1.1 G + TR), or None when the line lacks the fields to build it.

    Above 1 means the pass is in GMEM before the counter is read, and every counter
    value leaves it there (the credit can only lower the GMEM side), so its counter
    cannot change the answer.  Exactly 1 or below means the counter decides.
    """
    if None in (d["sysmem_pp"], d["gmem_pp"], d["pixels"]):
        return None
    pixels = d["pixels"]
    s = d["sysmem_pp"] * pixels
    g11 = d["gmem_pp"] * pixels * 11 // 10
    # TR is printed from the build that charges it; where it is not, the build either
    # does not charge it or tiles is 1, and TR = 0 is the only reading available.
    tr = d["tile_replay"] or 0
    denom = g11 + tr
    if denom == 0:
        # No attachment traffic on either side: GMEM only answers on its own if there is
        # sysmem traffic to avoid, and a pass with none on both sides is decided by the
        # credit, so the counter still decides it.
        return float("inf") if s > 0 else 1.0
    return s / denom


def useless(d):
    margin = blind_gmem_margin(d)
    return None if margin is None else margin > 1.0


def main():
    repo = pathlib.Path(__file__).resolve().parent.parent
    args = sys.argv[1:] or DEFAULT_DIRS
    files = []
    for a in args:
        p = pathlib.Path(a)
        if not p.is_absolute():
            p = repo / p
        if p.is_dir():
            files += sorted(p.glob("*.txt"))
        elif p.is_file():
            files.append(p)

    tot = defaultdict(int)
    last_change = defaultdict(list)
    ratios = []
    mix = defaultdict(int)
    per_file = []
    for f in files:
        rows = list(decisions(f))
        if not rows:
            continue
        n = len(rows)
        blind = sum(1 for d in rows if d["mean_samples"] == 0)
        known = [d for d in rows if useless(d) is not None]
        skip = sum(1 for d in known if useless(d))
        for d in known:
            ratios.append(blind_gmem_margin(d))
            tot["tr"] += 1 if d["tile_replay"] else 0
            mix[f"{d['sysmem_pp']}:{d['gmem_pp']}"] += 1
        # last index at which any identity changed its mind, in units of that
        # identity's own decision count
        seen = {}
        changes = {}
        for d in rows:
            h = d["hash"]
            seen[h] = seen.get(h, 0) + 1
            if h not in changes or changes[h][1] != d["mode"]:
                changes[h] = (seen[h], d["mode"])
        for h, (idx, _mode) in changes.items():
            if seen[h] > 1:
                last_change[f.parent.name].append(idx)
        tot["decisions"] += n
        tot["blind"] += blind
        tot["scored"] += len(known)
        tot["useless"] += skip
        try:
            shown = str(f.relative_to(repo))
        except ValueError:
            shown = str(f)  # a hand-made or out-of-repo log is scored the same way
        per_file.append((shown, n, blind, len(known), skip))

    print(f"{'file':<58} {'dec':>6} {'blind':>6} {'scored':>7} {'useless':>8} {'%useless':>9}")
    for name, n, blind, known, skip in per_file:
        pct = 100.0 * skip / known if known else 0.0
        print(f"{name:<58} {n:>6} {blind:>6} {known:>7} {skip:>8} {pct:>8.1f}%")

    scored = tot["scored"]
    print()
    # The ratio that decides it.  A pass can only ever skip its counter when the ratio
    # is above 1, so the maximum over a workload says how far from that the shapes are,
    # and a 0.0% with a maximum of 0.9 means "not close", not "not sampled".
    if ratios:
        ratios.sort()
        print(f"S / (1.1 G + TR) over the scored decisions: min {ratios[0]:.3f} "
              f"median {ratios[len(ratios) // 2]:.3f} max {ratios[-1]:.3f}   (skip needs > 1)")
        print(f"decisions with the tile-replay charge on: {tot['tr']} of {scored}")
        print(f"attachment mixes seen (sysmem_pp:gmem_pp): "
              + ", ".join(f"{k} x{v}" for k, v in sorted(mix.items(), key=lambda kv: -kv[1])[:8]))
    print(f"decisions {tot['decisions']}  scored {scored}  blind (mean_samples=0) {tot['blind']}")
    if scored:
        print(f"counter cannot change the answer: {tot['useless']} of {scored} "
              f"= {100.0 * tot['useless'] / scored:.1f}%")
    else:
        print("no line could be scored: the fields above are missing from these logs")

    print()
    print("last frame in which an identity still changed its mode (the wait a")
    print("\"stop sampling once stable\" rule would need, per log directory):")
    for group, idxs in sorted(last_change.items()):
        idxs = sorted(idxs)
        mid = idxs[len(idxs) // 2]
        print(f"  {group:<22} identities={len(idxs):>4}  median={mid:>4}  max={idxs[-1]:>5}")


if __name__ == "__main__":
    main()
