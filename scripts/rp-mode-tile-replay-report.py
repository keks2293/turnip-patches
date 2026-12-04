#!/usr/bin/env python3
"""Write the evidence log for the tile-replay charge (candidate 0053, patch 0053).

    python3 scripts/rp-mode-tile-replay-report.py > results/rp-mode-tile-replay.log

Three measurement trees, all of them clock-clean ABBA runs of one probe
(tests/a740-rp-bench.c, gpu_ns median per cycle, RP_CYCLES=24):

  chain-preference/   the two forced modes on the five-pass chain: what is achievable
  mode-replay/        candidate at k = 1 048 576 against itself, flag off vs on
  mode-replay-k2m/    the same pair at k = 2 097 152
  patch-check-k2m/    the whole crossover grid at k = 2 097 152, flag off vs on
  tile-counts*/       the diagnostic build's per-decision prints at each k

Both arms of every pair are the same .so; only the environment differs, so the delta is
the term and nothing else.  The two builds differ only in one constant
(TILE_REPLAY_BANDWIDTH), and each of them was controlled against the measurement baseline
artifact (out/sparse-tiled-guard, .so 7712daee2bdb) with the flag off.
"""
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPTS = os.path.join(REPO, "scripts")
RAW = os.path.join(REPO, "results", "raw", "rp-bench")


def run(argv):
    out = subprocess.run(argv, cwd=REPO, capture_output=True, text=True)
    if out.returncode != 0:
        sys.exit("failed: %s\n%s" % (" ".join(argv), out.stderr))
    print(out.stdout.rstrip())


def sha(path):
    p = os.path.join(REPO, "out", path, "SHA256SUMS")
    if os.path.exists(p):
        return open(p).read().split()[0]
    return "missing"


print("Tile-replay charge on the GMEM side of the render-mode decision (0053)")
print("=" * 100)
print("""
What is charged.  In GMEM mode the driver renders the renderpass once per tile, so every
draw call is emitted again for every tile after the first: cffdump of a 1600x900/8-draw
pass shows 48 CP_DRAW_INDX_OFFSET at 5 tiles.  get_optimal_mode
(src/freedreno/vulkan/tu_autotune.cc) charges GMEM for a binning pass but for nothing
else, so it has no term for that traffic.  The candidate adds

    gmem_bandwidth += (vsc_tile_count - 1) * drawcall_count * TILE_REPLAY_BANDWIDTH

behind TU_AUTOTUNE_FLAGS=tile_replay, off by default.  vsc_tile_count is the driver's own
tile count for the framebuffer, not ceil(area / bin): measured, 640x512 with colour+depth
renders in 1 tile.

Provenance.
  candidate .so  k = 2 MiB  out/mode-replay-k2m      %s
  diagnostic     k = 2 MiB  out/mode-replay-diag-k2m %s
  k = 1 MiB pair out/mode-replay-k1m, out/mode-replay-diag-k1m
  baseline       out/sparse-tiled-guard (dc235840b19 + 0051 + 0050)
  mesa tree      branch mode-replay-0053, commits eafd8683c76 (term) 80b7c4ca60c (k)
  clock state    every run below is at the top pstate (dominant_mhz == top_mhz == 680);
                 runs that were not are dropped by the summariser, n/all shows how many

Reproduce one pair:
  M=$PWD/out/mode-replay-k2m/freedreno_icd.hostout.json
  BASE_ICD=$M CAND_ICD=$M ROUNDS=5 RP_CYCLES=24 \\
    ENVNAME=mode-replay-k2m/s0-default-vs-replay \\
    BASE_ENV='RP_SHAPE=0' CAND_ENV='RP_SHAPE=0 TU_AUTOTUNE_FLAGS=tile_replay' \\
    scripts/run-rp-bench-ab.sh
""" % (sha("mode-replay-k2m"), sha("mode-replay-diag-k2m")))

print("1. Reference: what the five-pass chain wants when the mode is forced")
print("-" * 100)
run([sys.executable, os.path.join(SCRIPTS, "rp-ab-summary.py"),
     os.path.join(RAW, "chain-preference", "s0-gmem-vs-sysmem"),
     os.path.join(RAW, "chain-preference", "s1-gmem-vs-sysmem")])
print("""Neither the shipped estimator's 862 us nor the forced GMEM 776 us is what this chain
can do: 653 us in SYSMEM.  The estimator's GMEM bias is worth 15.8% of the chain.""")

print("2. Build control: candidate build with the flag off against the baseline build")
print("-" * 100)
run([sys.executable, os.path.join(SCRIPTS, "rp-ab-summary.py"),
     os.path.join(RAW, "mode-replay", "s0-control-baseartifact-vs-candflagoff"),
     os.path.join(RAW, "mode-replay", "s2-control-baseartifact-vs-candflagoff")])
print("""No unmeasured effect from the code itself: both deltas are below their own
run-to-run spread.""")

print("3. The coefficient decides which decisions the term reaches")
print("-" * 100)
print("--- k = 1 048 576 (below the chain's flip point)")
run([sys.executable, os.path.join(SCRIPTS, "rp-ab-summary.py"),
     os.path.join(RAW, "mode-replay", "s0-default-vs-replay"),
     os.path.join(RAW, "mode-replay", "s2-default-vs-replay"),
     os.path.join(RAW, "mode-replay", "s3-default-vs-replay")])
print("--- k = 2 097 152")
run([sys.executable, os.path.join(SCRIPTS, "rp-ab-summary.py"),
     os.path.join(RAW, "mode-replay-k2m", "s0-default-vs-replay"),
     os.path.join(RAW, "mode-replay-k2m", "s1-default-vs-replay")])
print("""The chain moves from -0.2% to -24.7% between the two coefficients and lands on the
forced-SYSMEM time (653 541 ns in section 1, 654 062 ns here): the term recovers all of
the estimator's GMEM loss on the chain, CPU side included.  The per-pass reason, from the
diagnostic build of each coefficient:""")
run([sys.executable, os.path.join(SCRIPTS, "rp-chain-passes.py"),
     os.path.join(RAW, "tile-counts"), os.path.join(RAW, "tile-counts-k2m")])
print("""One decision changes between the two builds - the depth-only shadow pass, 8 draws
in 2 tiles - and that single decision is worth 214 us of the cycle.  The G-buffer pass
(8 draws, 12 tiles) flips already at k = 3.2e5 and is neutral, which is why k = 1 048 576
moved nothing.""")

print("4. The crossover grid, k = 2 097 152")
print("-" * 100)
run([sys.executable, os.path.join(SCRIPTS, "rp-mode-patch-check-report.py"),
     "--check", "patch-check-k2m"])
print("""Shape 2 is the depth-tested forward pass, where the map says SYSMEM is faster: the
term moves every cell with more than one tile onto the better forced mode ('vs best' 0%),
-6% to -36%.  Shape 3 is the blended pass with a loaded colour attachment, where GMEM is
faster: no cell moves, so the term does not buy shape 2 with shape 3.  The eight 1-tile
shape-2 cells stay wrong (+34% to +117%): (tiles - 1) is 0 there, and the per-pass term
that would reach them fits the map with a 9% margin at best
(scripts/rp-mode-map-fit.py), which is not a coefficient worth shipping.""")

print("5. Where the coefficient could sit")
print("-" * 100)
print("""Three independent workloads put bounds on k, all of them measured:

  lower  1.22e6  the depth-only shadow pass of the chain (gap 9.79e6 over (2-1) x 8 draws);
                 below it the chain keeps its 24.7% loss, measured at k = 1 048 576
  lower  1.15e6  shape-2 cell s2-1280x720-d4-ts, from the fit over 47 constrained cells
  upper  3.69e6  shape-3 cell s3-2560x1440-d4-ts, where GMEM is 25% faster and the charge
                 must not outweigh the loaded-attachment traffic the model already knows

so 1.22e6 < k < 3.69e6, 3.0x wide, and 2 097 152 sits 1.72x above the lower and 1.76x
below the upper.  The window is the caveat as much as the justification: it is measured on
one a740, with one probe, on two single-pass shapes plus one five-pass chain.  What is
supported by the command stream rather than by fitting is the shape of the term - one
fixed charge per draw per extra tile, because GMEM re-emits draws once per tile.
""")
