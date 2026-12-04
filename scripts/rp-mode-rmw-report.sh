#!/bin/bash
# Regenerate results/rp-mode-rmw-rule.log: the prose and the captured decision tables
# live in this file, the measurements are re-read from results/raw/ so the log cannot
# drift from the runs it reports.  Sections 1-3 only read; section 4 is captured (it
# needs the GPU), the command that produced it is printed with it.
set -euo pipefail
cd "$(dirname "$0")/.."
out=${OUT:-results/rp-mode-rmw-rule.log}

header() {
cat <<'EOF'
RMW-keyed draw credit in the render-mode estimator: offline scoring, live A/B, decisions (0057, on by default in 0058)
====================================================================================================

What is changed.  The bandwidth estimator discounts the draw-call traffic it charges the
GMEM side by a factor of ten, a number its own comment calls randomly chosen
(src/freedreno/vulkan/tu_autotune.cc, bandwidth_algo::get_optimal_mode):

    sysmem = sysmem_pp * pixels + D
    gmem   = (gmem_pp * pixels * 11 + D) / 10        choose SYSMEM iff sysmem <= gmem

results/rp-mode-feature.log shows what that discount is really worth: holding fragment
work and the per-pixel attachment traffic fixed, the tiled path wins only where samples
both survive and *read* the destination (blending, or a read-back logic op), and loses by
2-65% where they merely write.  So the credit is priced from that traffic alone:

    coalesced      = 2 * (mean_samples - pixels) * rmw_bandwidth_per_sample
    gmem_bandwidth = gmem_pp * pixels * 11/10 + D - coalesced

rmw_bandwidth_per_sample is the read-modify-write part of the per-sample colour traffic,
computed in tu_calc_bandwidth (tu_pipeline.cc) where the code already adds write_bpp a
second time for a destination read, and reported as color_rmw_bandwidth_per_sample and
summed per render pass next to drawcall_bandwidth_per_sample_sum.  The factor of two is
the repeated read plus the intermediate write it forces; (mean_samples - pixels) is a
lower bound on the repeats, because the CP counter counts samples that passed and not the
distinct pixels they hit.

No constant in it is tuned: the 11/10 per-pixel penalty and the doubling inside
color_bandwidth_per_sample are the ones the code already had, and the tile-replay charge
of 0053/0056 is untouched.

Provenance.
  mesa tree      /tmp/opencode/mesa27-modefix, branch tile-replay-default
                 commits 3956b058a9a (the rule) and 9b9dea405b2 (the default), on top of
                 2f62ccb3e33 (= 0056)
  patches        patches/0057-turnip-gmem-rmw-coalesce-cost.patch (the rule, behind
                 TU_AUTOTUNE_FLAGS=rmw_coalesce) and
                 patches/0058-turnip-gmem-rmw-coalesce-default.patch (on by default)
  candidate .so  out/rmw-coalesce         c7cbbfbcb7b955a8b4dc324e9b1d541900cd299d4016078c29e597bfaed610a0
                 (0057: the rule present, off unless the environment names it)
  default .so    out/rmw-coalesce-default 030a066ef6e286bc19fcf9f5e8ba86e3fdf2b793132f10e4946d337bca622e65
                 (0057 + 0058: the state that ships)
  diagnostic     out/rmw-coalesce-diag the same tree with TU_AUTOTUNE_DEBUG_LOG_BANDWIDTH 1;
                 rebuilding log-free after restoring that define came back byte-identical
  probe          /var/home/armada/opencode/build/a740-rp-bench4 (tests/a740-rp-bench.c rev 4)
  baseline       the same .so with TU_AUTOTUNE_FLAGS=no_rmw_coalesce, i.e. the shipped 0056
                 behaviour: both arms of every pair below are one binary, so the only
                 difference between them is the modifier bit
  clock state    every table says how many of its runs had a dominant clock below the top
                 clock (680 MHz here); the offline scoring is graded twice, once over every
                 cell and once over the cells whose runs held the top clock

Reproduce a live pair (the same with the other cells, and ROUNDS=5 RP_SHAPE=5 for the
frame; RP_PIPE 0..5 is the pipeline of results/rp-mode-feature.log):
  ICD=$PWD/out/rmw-coalesce/freedreno_icd.hostout.json
  BASE_ICD=$ICD CAND_ICD=$ICD BASE_ENV='TU_AUTOTUNE_FLAGS=no_rmw_coalesce' \
  CAND_ENV='TU_AUTOTUNE_FLAGS=rmw_coalesce' ROUNDS=3 RP_SHAPE=2 RP_PIPE=0 \
    RP_W=640 RP_H=512 RP_DRAWS=8 RP_CYCLES=400 \
    OUTDIR=/tmp/opencode/rp-bench/rmwab-p0-640x512-d8 scripts/run-rp-bench-ab.sh
EOF
}

notes() {
cat <<'EOF'
4. Identity by identity, inside one frame (captured, needs the GPU)

   The frame of results/rp-many-hash.log holds 16 renderpass identities (RP_SHAPE=5, four
   extents by four draw counts, depth-tested and blended kinds alternating), so the
   estimator has to hold sixteen answers at once and each can be scored against the map.
   Four of the sixteen are the d=4 cells, which ignore_small_rp skips (fewer than five
   draws), leaving twelve that decide.

     DIAG_ICD=$PWD/out/rmw-coalesce-diag/freedreno_icd.hostout.json \
     CYCLES=8 ENVNAME='TU_AUTOTUNE_FLAGS=no_rmw_coalesce' python3 scripts/rp-many-hash-decisions.py

   Columns: the tile count of the last cycle, then per cycle the mean_samples the model
   saw and the mode it chose (SY = SYSMEM, GM = GMEM).  First the shipped rule:

   cell (area, draws, kind)        tiles* | per cycle: samples -> mode
    640x512  d=8  blend |     1 | SY SY SY GM GM GM GM GM GM
    640x512  d=16 depth |     1 | SY SY SY GM GM GM GM GM GM
    640x512  d=32 blend |     1 | SY SY SY GM GM GM GM GM GM
   1280x720  d=8  depth |     3 | SY SY SY SY SY SY SY SY SY
   1280x720  d=16 blend |     2 | SY SY SY GM GM GM GM GM GM
   1280x720  d=32 depth |     3 | SY SY SY SY SY SY SY SY SY
   1600x900  d=8  blend |     2 | SY SY SY GM GM GM GM GM GM
   1600x900  d=16 depth |     5 | SY SY SY SY SY SY SY SY SY
   1600x900  d=32 blend |     2 | SY SY SY GM GM GM GM GM GM
   1920x1080 d=8  depth |     6 | SY SY SY SY SY SY SY SY SY
   1920x1080 d=16 blend |     3 | SY SY SY GM GM GM GM GM GM
   1920x1080 d=32 depth |     6 | SY SY SY SY SY SY SY SY SY
   cycle 1: 12/12 SYSMEM; last cycle: 5/12 SYSMEM, 0 with mean_samples=0
   cells whose mode changed between cycles: 7

   and with TU_AUTOTUNE_FLAGS=rmw_coalesce, same run, same binary:

    640x512  d=8  blend |     1 | SY SY SY GM GM GM GM GM GM
    640x512  d=16 depth |     1 | SY SY SY SY SY SY SY SY SY
    640x512  d=32 blend |     1 | SY SY SY GM GM GM GM GM GM
   1280x720  d=8  depth |     3 | SY SY SY SY SY SY SY SY SY
   1280x720  d=16 blend |     2 | SY SY SY GM GM GM GM GM GM
   1280x720  d=32 depth |     3 | SY SY SY SY SY SY SY SY SY
   1600x900  d=8  blend |     2 | SY SY SY GM GM GM GM GM GM
   1600x900  d=16 depth |     5 | SY SY SY SY SY SY SY SY SY
   1600x900  d=32 blend |     2 | SY SY SY GM GM GM GM GM GM
   1920x1080 d=8  depth |     6 | SY SY SY SY SY SY SY SY SY
   1920x1080 d=16 blend |     3 | SY SY SY GM GM GM GM GM GM
   1920x1080 d=32 depth |     6 | SY SY SY SY SY SY SY SY SY
   cycle 1: 12/12 SYSMEM; last cycle: 6/12 SYSMEM, 0 with mean_samples=0
   cells whose mode changed between cycles: 6

   One identity moves: 640x512/d=16/depth, the 1-tile cell the per-tile charge cannot
   reach, which the map measures SYSMEM 93% faster (40 624 vs 78 489 ns).  None of the six
   blended identities leaves GMEM, the four multi-tile depth cells stay in SYSMEM, and the
   moving cell crosses once, at the cycle the samples counter arrives - the same startup
   transient the shipped rule already pays, and the credit cannot oscillate because the
   counter it reads is not affected by the mode it decides.  The cell's own predicted gain
   (-37.9 us) against the frame delta measured in sec. 3 (-29.3 us) is the same decision
   seen from two distances.

EOF
}

reading() {
cat <<'EOF'
6. Reading

   * Offline, over the 57 cells whose own spread decides the sign, the /10 discount picks
     the slower mode in 31 of them and costs 7.34% of the fastest achievable time; with
     the tile-replay charge on top, 15 and 2.33%; this rule, 0 and 0%.  Graded on the 43
     cells whose runs held the top clock: 24, 8, 0.
   * Live, six of twelve cells move, all of them to the faster mode, up to -39.3%.  Eight
     controls do not move at all: five where GMEM measures faster (so the credit has to
     leave them in GMEM, and does), one where the driver was already right, and two
     undecided cells whose delta stays inside their own spread.
   * The frame of sixteen identities gets 0.51% faster and shows why the frame number is
     small while the cell numbers are not: eight of its twelve decisions were already
     right, one is fixed, and the four d=4 cells are not decided at all.
   * What the rule is not: it is not a claim that blending means GMEM.  p2 blends and
     measures SYSMEM 19-65% faster, because its samples are rejected and never read the
     destination, and the credit gives it nothing to gain (mean_samples == pixels).
   * Failure modes worth naming.  (a) mean_samples is a frame stale and 0 in the first
     frames; there the credit is 0, which is the direction that picks the default, SYSMEM.
     (b) A pass that blends the same tenth of the frame eight times has mean_samples above
     pixels only in proportion to the pixels it touches, so it is undercredited and stays
     in SYSMEM: the rule can miss a GMEM win, it cannot invent one.  (c) The factor of two
     assumes the intermediate write of a read-modify-write round goes to memory in SYSMEM
     rendering, which is what the estimator's own model says (it counts the read by adding
     write_bpp a second time) but is not separately measured here.
   * The default flip, measured as a user of the stack gets it - two builds and no
     environment difference - reproduces the flag: -39.5% on the forward pass, -15.0% on
     the depth-write-off cell, -0.50% on the frame of sixteen identities, and 0 to +0.1%
     on the four cells where the estimator was already right.  p2's -39.2% falls just
     inside a floor that one noisy round inflated to 21.6 us, so sec. 5 cannot call it an
     effect on its own; the same cell is -39.3% on a 104 ns floor in sec. 2.
   * Not measured: any game, any FPS, and any pass kind outside the probe's shapes.  The
     estimator is shared by every render pass, so a flip of this default in a real frame
     could move a shape this vehicle does not build; that is why the default flip is its
     own patch (0058), gated in sec. 5 on two builds and no environment difference rather
     than on the flag, and why TU_AUTOTUNE_FLAGS=no_rmw_coalesce is kept as the way back.
EOF
}

# The section between them is generated from raw logs, so it is not part of the heredoc.
default_flip() {
    echo "5. The default flip (0058): two builds, no environment difference at all"
    echo "   baseline out/tile-replay-default (0056) vs candidate out/rmw-coalesce-default"
    echo "   (0057 + 0058); p2 is the cell whose floor one noisy round inflated:"
    echo
    python3 scripts/rp-mode-flag-ab-report.py results/raw/rp-bench/rmw-default/*
    echo
    echo "   The frame reproduces the flag's own measurement (-29 323 ns) to 2%, the two"
    echo "   predicted cells land on their forced-SYSMEM times, and nothing moves in the four"
    echo "   cells where the estimator was already right.  Reproduce:"
    echo "     OLD=$PWD/out/tile-replay-default/freedreno_icd.hostout.json"
    echo "     NEW=$PWD/out/rmw-coalesce-default/freedreno_icd.hostout.json"
    echo "     BASE_ICD=\${OLD} CAND_ICD=\${NEW} BASE_ENV='X=1' CAND_ENV='X=1' \\"
    echo "       ROUNDS=5 RP_SHAPE=5 RP_CYCLES=400 \\"
    echo "       OUTDIR=/tmp/opencode/rp-bench/rmwdef-shape5 scripts/run-rp-bench-ab.sh"
    echo
    echo "   The way back, the same two builds the other way round: the new build with the"
    echo "   credit switched off has to equal the build that never had it, so that"
    echo "   TU_AUTOTUNE_FLAGS=no_rmw_coalesce is a route back rather than a third state."
    echo "   Zero of four cells move:"
    echo
    python3 scripts/rp-mode-flag-ab-report.py --off 'arm=old-default' --on 'no_rmw_coalesce' \
        results/raw/rp-bench/rmwoff-*
    echo
    echo "   And the names themselves, on both builds (what a spelling resolves to, including"
    echo "   what naming one modifier does to the two defaults): results/rp-autotune-flags.log,"
    echo "   generated by scripts/rp-autotune-flags-log.sh."
    echo
}

{
    header
    echo
    echo "1. Offline: the rule scored against every measured cell whose own spread decides"
    echo "   (scripts/rp-mode-rmw-rule.py; terms from results/raw/rp-bench/{map-decisions,"
    echo "   tile-counts,feature-decisions}, gpu_ns medians from results/raw/rp-bench/{map,feature})"
    echo
    python3 scripts/rp-mode-rmw-rule.py
    echo
    echo "   rmw1/rmw2 are the new rule with the credit counting one or both rounds, shipped is"
    echo "   the /10 discount, +replay is the same with the 2 MiB tile-replay charge of 0056,"
    echo "   which is the state that ships today.  The last lines are the largest tile-replay"
    echo "   charge each draw rule tolerates while every cell stays on the measured side: under"
    echo "   the /10 discount there is none, because it already mispicks with the charge off;"
    echo "   under the credit for both rounds 2.62 MiB, so the 2 MiB that ships sits inside the"
    echo "   window of the rule it now sits on top of."
    echo
    echo "2. Live: one .so, the flag the only difference, the driver deciding (gpu_ns per cycle)"
    echo "   pN is RP_SHAPE=2 RP_PIPE=N, s2/s3 are the map's shapes, -ts means both arms got"
    echo "   TU_AUTOTUNE_FLAGS=tune_small because the cell has fewer than five draws."
    echo
    python3 scripts/rp-mode-flag-ab-report.py results/raw/rp-bench/rmw-ab/*
    echo
    echo "   Controls: the cells where GMEM measures faster, so both arms must stay in GMEM; the"
    echo "   cell where the driver was already right; and the cell the charged estimator still"
    echo "   gets wrong (s3-1920x1080-d2-ts, SYSMEM 14% faster in the map):"
    echo
    python3 scripts/rp-mode-flag-ab-report.py results/raw/rp-bench/rmw-controls/*
    echo
    echo "3. The frame of sixteen renderpass identities, gpu_ns per cycle (RP_SHAPE=5, 400 cycles,"
    echo "   five rounds, ABBA):"
    echo
    python3 scripts/rp-mode-flag-ab-report.py results/raw/rp-bench/rmwctl-shape5
    echo
    notes
    default_flip
    reading
} >"$out"
echo "wrote $out ($(wc -l <"$out") lines)"
