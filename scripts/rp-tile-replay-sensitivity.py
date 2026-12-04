#!/usr/bin/env python3
"""How wrong can the tile-replay coefficient (k) be before a decision changes?

Candidate 0053 adds one term to the GMEM side of the bandwidth estimator:

    gmem_bandwidth += (vsc_tile_count - 1) * drawcall_count * k,   k = 2 MiB

and its commit text admits k is fitted on one a740 from three workload kinds inside a
3.0x window (1.22e6 < k < 3.69e6).  "The window is the risk" is only a statement about
how it was fitted unless someone says what happens to a decision when k moves.  This
script says it, per cell, without changing the driver: the diagnostic build prints every
term of the comparison, so the multiplier at which a cell changes its mind is arithmetic.

For a cell, let S be sysmem_bandwidth, G0 the GMEM side without the charge, C the charge
(tile_replay_bandwidth, printed).  The estimator takes SYSMEM when S <= G0 + k' * (C/k),
so the boundary is

    r = (S - G0) / C

and the cell's mode changes when k is scaled by r.  A GMEM cell with r = 2.5 survives the
coefficient being 2.5x too large; a SYSMEM cell that the charge just flipped has r < 1 and
flips back at r * k, which is how close a fix is to being a break.

Both sides of that ratio grow with the draw count while the per-pixel terms do not change,
so r is nearly independent of draws: the script checks this by printing r at several draw
counts for the same extent.

Usage:
  scripts/rp-tile-replay-sensitivity.py            # shape 5 grid + the singles table
  CELLS=grid scripts/rp-tile-replay-sensitivity.py # only the 16-identity frame
  DIAG_ICD=/path/icd.json scripts/rp-tile-replay-sensitivity.py

Runs the probe under the diagnostic ICD (the only build with the term print compiled in).
Read-only with respect to the repository.
"""
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIAG = os.environ.get(
    "DIAG_ICD", os.path.join(REPO, "out/mode-replay-diag-k2m/freedreno_icd.hostout.json"))
BIN = os.environ.get("RP_BIN", "/var/home/armada/opencode/build/a740-rp-bench")
WHICH = os.environ.get("CELLS", "both")
CYCLES = int(os.environ.get("CYCLES", "8"))

DEC_RE = re.compile(r"autotune-bw ([0-9a-f]+): (\d+) selecting (\w+)")
TERM_RE = re.compile(
    r"render_areas\[0\]=(\d+)x(\d+).*?sysmem_bandwidth=(\d+), gmem_bandwidth=(\d+), "
    r"vsc_tile_count=(\d+), tile_replay_bandwidth=(\d+)")

# The singles table: the passes where a wrong k could cost the most.  A blended pass is
# the only kind whose measured optimum is GMEM (results/rp-mode-map.log: GMEM 20-37%
# faster), so it is the only kind the charge can break; a depth-tested pass is SYSMEM-
# better in every cell the map measured, so there the charge can only help.  Large tile
# counts are the worst case for the charge, hence the large extents.
SINGLES = [(shape, w, h, d)
           for shape in (3, 2)
           for (w, h) in ((1280, 720), (1920, 1080), (2560, 1440))
           for d in (8, 32, 128)]


def probe(env_extra, shape, w, h, draws, cycles):
    env = dict(os.environ)
    env.update(VK_DRIVER_FILES=DIAG, RP_SHAPE=str(shape), RP_DRAWS=str(draws),
               RP_CYCLES=str(cycles))
    if w and h:
        env.update(RP_W=str(w), RP_H=str(h))
    for word in env_extra.split():
        k, _, v = word.partition("=")
        env[k] = v
    p = subprocess.run([BIN], env=env, capture_output=True, text=True)
    out, pending = [], None
    for line in p.stderr.splitlines():
        m = DEC_RE.search(line)
        if m:
            if pending:
                out.append(pending)
            pending = {"hash": m.group(1), "draws": int(m.group(2)), "mode": m.group(3)}
            continue
        t = TERM_RE.search(line)
        if t and pending is not None:
            pending.update(area=(int(t.group(1)), int(t.group(2))), sysmem=int(t.group(3)),
                           gmem=int(t.group(4)), tiles=int(t.group(5)), charge=int(t.group(6)))
            out.append(pending)
            pending = None
    if pending:
        out.append(pending)
    return out


def last_per_hash(entries):
    keep = {}
    for e in entries:
        keep[e["hash"]] = e
    return list(keep.values())


def row(label, e):
    """Print one cell: its decision with the charge, and the k-multiplier boundary."""
    s, g, c = e["sysmem"], e["gmem"], e["charge"]
    g0 = g - c
    if c == 0:
        note = "no charge (driver tile count 1)" if e["tiles"] <= 1 else "charge 0?"
        print(f"  {label} | tiles {e['tiles']:2d} | {e['mode']:<6} |"
              f" {'-':>8} | {note}")
        return
    r = (s - g0) / c
    if e["mode"] == "GMEM":
        note = f"survives k up to {r:.2f}x"
    else:
        note = f"would return to GMEM at {r:.2f}x k"
    print(f"  {label} | tiles {e['tiles']:2d} | {e['mode']:<6} | {r:8.2f} | {note}"
          f"   S={s / 1e6:.1f}M G0={g0 / 1e6:.1f}M C={c / 1e6:.1f}M")


def main():
    if not os.path.exists(DIAG):
        sys.exit(f"diagnostic ICD missing: {DIAG}")

    print("Boundary multiplier on k (2 MiB): r = (sysmem_bandwidth - gmem_bandwidth_uncharged)"
          " / charge")
    print("A GMEM cell is safe while k stays below r x 2 MiB; the fitted 0053 window is 0.58x - 1.76x.")
    print()

    if WHICH in ("grid", "both"):
        print("shape 5 frame (16 identities, one command buffer), TU_AUTOTUNE_FLAGS=tile_replay:")
        for e in sorted(last_per_hash(probe("TU_AUTOTUNE_FLAGS=tile_replay", 5, 0, 0, 8, 8)),
                        key=lambda e: (e["area"], e["draws"])):
            row(f"{e['area'][0]:4d}x{e['area'][1]:<4d} d={e['draws']:<3d}", e)
        print()

    if WHICH in ("singles", "both"):
        print("singles, same flag, the kinds and sizes where a wrong k costs the most:")
        for (shape, w, h, d) in SINGLES:
            kind = "blend" if shape == 3 else "depth"
            es = last_per_hash(probe("TU_AUTOTUNE_FLAGS=tile_replay", shape, w, h, d, CYCLES))
            for e in es:
                row(f"{kind} {w}x{h} d={d:<3d}", e)

    print()
    print("Read: the charge and the sysmem attachment traffic both scale with the draw")
    print("count, so r barely moves with draws - the large-extent cells above are the")
    print("binding ones because the tile count (and so the charge per pass) grows fastest")
    print("with area.")


if __name__ == "__main__":
    main()
