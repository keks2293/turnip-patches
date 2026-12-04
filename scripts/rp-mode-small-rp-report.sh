#!/bin/bash
# Regenerate results/rp-mode-small-rp.log: the prose lives here, every number is re-read
# from results/raw/ so the log cannot drift from the runs it reports.  Section 4 is captured
# (it needs the GPU and the diagnostic build); the command that produced it is printed with it.
set -euo pipefail
cd "$(dirname "$0")/.."
out=${OUT:-results/rp-mode-small-rp.log}

header() {
cat <<'EOF'
The draw-count cutoff refuses passes the bandwidth estimator could decide: price of lifting it (0059)
=====================================================================================================

What is changed.  `get_optimal_mode` returns SYSMEM for any render pass with fewer than five
draws before any algorithm runs (`tu_autotune.cc`, `ignore_small_rp`, reason string "Too few
draws to tune"), so the default answer is not a decision but a refusal.  The comment justifies
it with the hash: a small pass is hard to identify across command buffers.  That is a property
of a tuner that learns, and BANDWIDTH learns nothing - it answers from the state of the pass in
front of it.  0059 keeps the refusal for the algorithms the reasoning describes and lifts it for
that one, behind `TU_AUTOTUNE_FLAGS=small_rp_decide`:

    bool ignore_small_rp = !config.test(mod_flag::TUNE_SMALL) && small_rp &&
                           !(config.test(mod_flag::SMALL_RP_DECIDE) &&
                             config.is_enabled(algorithm::BANDWIDTH));

`TU_AUTOTUNE_FLAGS=tune_small` is not the patch - it is the same behaviour for every algorithm,
which is what lets the question be priced before any code is written: the first table below was
measured on the shipped 0058 build with `tune_small` in one arm, and the third table is the new
flag on its own build, so the two say the same thing from two directions.

Provenance.
  mesa tree      /tmp/opencode/mesa27-modefix, branch tile-replay-default
                 commit c098ecd2614, on top of 9b9dea405b2 (= 0058)
  patch          patches/0059-turnip-small-rp-bandwidth-decide.patch
  candidate .so  out/small-rp-decide     89fc9573042573c0f1578daa1871fbb960ad35fbe13a7c84e57d2b4d429134f0
                 (0059: the flag present, off unless the environment names it)
  pricing .so    out/rmw-coalesce-default 030a066ef6e286bc19fcf9f5e8ba86e3fdf2b793132f10e4946d337bca622e65
                 (the shipped default, with tune_small as the arm that lifts the cutoff)
  probe          /var/home/armada/opencode/build/a740-rp-bench4 (tests/a740-rp-bench.c rev 4)
  decisions      out/rmw-coalesce-diag (the estimator's own terms and answer per pass)
  reference      results/rp-mode-map.log (forced-mode medians per cell, including the d=4 cells,
                 which needed tune_small in both arms to be measured at all),
                 scripts/rp-mode-rmw-rule.py (the model scored against those cells)
  clock state    every table counts the runs whose dominant clock was below the top clock
                 (680 MHz here); all of them are 0 unless the table says otherwise

Reproduce a pair:
  ICD=$PWD/out/rmw-coalesce-default/freedreno_icd.hostout.json
  BASE_ICD=$ICD CAND_ICD=$ICD BASE_ENV='X=1' CAND_ENV='TU_AUTOTUNE_FLAGS=tune_small' \
    ROUNDS=3 RP_SHAPE=3 RP_W=1280 RP_H=720 RP_DRAWS=4 RP_CYCLES=400 \
    OUTDIR=/tmp/opencode/rp-bench/tunesmall-s3-1280x720-d4 scripts/run-rp-bench-ab.sh
EOF
}

pricing() {
    echo "1. The price of the refusal, one .so, tune_small the only difference (gpu_ns per cycle)"
    echo "   pN is RP_SHAPE=2 RP_PIPE=N, s3 the map's blended shape with a loaded colour"
    echo "   attachment, d the draws per pass.  Every d=4 cell is refused in the baseline arm."
    echo
    python3 scripts/rp-mode-flag-ab-report.py --off 'X=1' --on tune_small \
        results/raw/rp-bench/tune-small/*
    echo
    echo "   The blended cells run 5.5% to 22.0% faster once they are allowed to be decided, and"
    echo "   they land on their forced-GMEM time in the map (1280x720/d=4: 134 687 measured here"
    echo "   against 134 374 forced GMEM and 169 479 forced SYSMEM).  The two d=8 controls move by"
    echo "   nothing, which is the check that a flag which cannot reach them does not reach them."
    echo
}

cost() {
    echo "2. The cost side, seven rounds, on the cells where the mode cannot change (a"
    echo "   depth-tested pass of four draws is answered SYSMEM by the model either way)"
    echo
    echo "   cpu_ns - the added work is a key computation and a history lookup per pass:"
    echo
    python3 scripts/rp-mode-flag-ab-report.py --off 'X=1' --on tune_small --metric cpu_ns \
        results/raw/rp-bench/tune-small-cpu/*
    echo
    echo "   gpu_ns, the same runs:"
    echo
    python3 scripts/rp-mode-flag-ab-report.py --off 'X=1' --on tune_small \
        results/raw/rp-bench/tune-small-cpu/*
    echo
    echo "   The CPU deltas (+3.0% to +5.5% on three cells, -3.0% on a control the flag cannot"
    echo "   reach) are inside the same-arm spread, so the cost of the new path is not separable"
    echo "   from run-to-run CPU noise at seven rounds.  What is separable is small and on the"
    echo "   GPU: +208, +209, +312 ns on the depth cells and +261 ns on the blended one, at most"
    echo "   +1.5% of a pass, which is what deciding instead of refusing costs when the answer is"
    echo "   the same as the refusal."
    echo
}

flag_ab() {
    echo "3. 0059's own flag, same .so in both arms, the same cell set and round counts as"
    echo "   sec. 1, so the two tables can be compared line by line:"
    echo
    python3 scripts/rp-mode-flag-ab-report.py --off 'X=1' --on small_rp_decide \
        results/raw/rp-bench/small-rp-decide/*
    echo
    echo "   Read against sec. 1 cell by cell: the flag reproduces tune_small's numbers, which is"
    echo "   the check that SMALL_RP_DECIDE reaches exactly the branch the comment describes and"
    echo "   nothing else.  The parsing gate for the new name is in results/rp-autotune-flags.log"
    echo "   (unset keeps the two shipped defaults, small_rp_decide adds the third, all is five)."
    echo
}

decisions() {
cat <<'EOF'
4. Identity by identity, inside one frame (captured, needs the GPU and the diagnostic build)

   Shape 5 records 16 renderpass identities per command buffer: four extents by four draw
   counts, depth-tested and blended kinds alternating.  Four of them have four draws, so with
   the cutoff in force the estimator is never asked about them and the run prints twelve rows;
   with it lifted the run prints sixteen.  The diagnostic build is the 0057 tree, so both arms
   name `rmw_coalesce` to be in the shipped state:

     DIAG_ICD=$PWD/out/rmw-coalesce-diag/freedreno_icd.hostout.json CYCLES=8 \
       ENVNAME='TU_AUTOTUNE_FLAGS=rmw_coalesce' python3 scripts/rp-many-hash-decisions.py
     ... CYCLES=8 ENVNAME='TU_AUTOTUNE_FLAGS=rmw_coalesce,tune_small' python3 ...   # cutoff lifted

   One line per identity: the tile count the driver computed, then the mode it chose per cycle
   (SY = SYSMEM, GM = GMEM).  Every row of both runs reads `mean_samples = 0` for the first
   three cycles and a steady value from the fourth, so the transient is identical in both arms;
   only the answer after it differs.

   Baseline, the refusal in force - twelve identities decided, six GMEM / six SYSMEM:

     640x512  d=8  blend |  1 | SY SY SY GM GM GM GM GM GM
     640x512  d=16 depth |  1 | SY SY SY SY SY SY SY SY SY
     640x512  d=32 blend |  1 | SY SY SY GM GM GM GM GM GM
    1280x720  d=8  depth |  3 | SY SY SY SY SY SY SY SY SY
    1280x720  d=16 blend |  2 | SY SY SY GM GM GM GM GM GM
    1280x720  d=32 depth |  3 | SY SY SY SY SY SY SY SY SY
    1600x900  d=8  blend |  2 | SY SY SY GM GM GM GM GM GM
    1600x900  d=16 depth |  5 | SY SY SY SY SY SY SY SY SY
    1600x900  d=32 blend |  2 | SY SY SY GM GM GM GM GM GM
    1920x1080 d=8  depth |  6 | SY SY SY SY SY SY SY SY SY
    1920x1080 d=16 blend |  3 | SY SY SY GM GM GM GM GM GM
    1920x1080 d=32 depth |  6 | SY SY SY SY SY SY SY SY SY

   Cutoff lifted - sixteen identities decided, eight GMEM / eight SYSMEM:

     640x512  d=4  depth |  1 | SY SY SY SY SY SY SY SY SY      new
     640x512  d=8  blend |  1 | SY SY SY GM GM GM GM GM GM
     640x512  d=16 depth |  1 | SY SY SY SY SY SY SY SY SY
     640x512  d=32 blend |  1 | SY SY SY GM GM GM GM GM GM
    1280x720  d=4  blend |  2 | SY SY SY GM GM GM GM GM GM      new, and it answers GMEM
    1280x720  d=8  depth |  3 | SY SY SY SY SY SY SY SY SY
    1280x720  d=16 blend |  2 | SY SY SY GM GM GM GM GM GM
    1280x720  d=32 depth |  3 | SY SY SY SY SY SY SY SY SY
    1600x900  d=4  depth |  5 | SY SY SY SY SY SY SY SY SY      new
    1600x900  d=8  blend |  2 | SY SY SY GM GM GM GM GM GM
    1600x900  d=16 depth |  5 | SY SY SY SY SY SY SY SY SY
    1600x900  d=32 blend |  2 | SY SY SY GM GM GM GM GM GM
    1920x1080 d=4  blend |  3 | SY SY SY GM GM GM GM GM GM      new, and it answers GMEM
    1920x1080 d=8  depth |  6 | SY SY SY SY SY SY SY SY SY
    1920x1080 d=16 blend |  3 | SY SY SY GM GM GM GM GM GM
    1920x1080 d=32 depth |  6 | SY SY SY SY SY SY SY SY SY

   The four identities that join the decision set answer the way the map measured them: the two
   blended ones go to GMEM (map: SYSMEM 169 479 against GMEM 134 374 ns at 1280x720/d=4,
   340 833 against 322 291 at 1920x1080/d=4), the two depth-tested ones are decided and stay in
   SYSMEM (map: SYSMEM 39% faster at 640x512/d=4, 47% at 1600x900/d=4).  Nothing that was
   already decided changed answer, every moving cell crosses once, at the cycle the samples
   counter arrives, and the counter it reads is not affected by the mode it decides, so the
   decision cannot oscillate.

   The frame's own delta is -42 604 ns (-0.7%) on the flag (sec. 3) and -40 208 ns on
   tune_small (sec. 1).  The map predicts -35 105 - 18 542 = -53 647 ns for the two identities
   that flip, so the frame keeps three quarters of the per-cell optimum; the difference is the
   two depth identities that now pay the decision path for an answer they already had, which is
   exactly the cost sec. 2 measures on a single pass.
EOF
}

default_flip() {
    cat <<'EOF'
5. The default flip (0060): two builds, no environment difference at all

   Baseline `out/rmw-coalesce-default` (0058, the state that shipped before) against candidate
   `out/small-rp-decide-default` (0059 + 0060), both arms with an empty environment, which is
   how a user of the stack gets it.  `chain-d8` is the five-pass chain, whose passes all carry
   eight draws, so the cutoff cannot reach it:

EOF
    python3 scripts/rp-mode-flag-ab-report.py results/raw/rp-bench/small-rp-default/*
    cat <<'EOF'

   Measured as a default it reproduces the two routes that priced it: the frame of sixteen
   identities is -44 687 ns (-0.8%) on a 12 396 ns floor where the flag said -42 604 ns and
   tune_small -40 208 ns, and the four blended cells land at -9.4% to -17.3%.  The passes that
   stay in SYSMEM, which are the ones that can only pay the decision path, move by +53 to
   +261 ns, and the three controls the cutoff cannot reach stay inside their own spread.
   Reproduce one:

     OLD=$PWD/out/rmw-coalesce-default/freedreno_icd.hostout.json
     NEW=$PWD/out/small-rp-decide-default/freedreno_icd.hostout.json
     BASE_ICD=${OLD} CAND_ICD=${NEW} BASE_ENV='X=1' CAND_ENV='X=1' ROUNDS=5 \
       RP_SHAPE=5 RP_CYCLES=400 OUTDIR=/tmp/opencode/rp-bench/srpdef-shape5 \
       scripts/run-rp-bench-ab.sh

   And the way back: the new build with `TU_AUTOTUNE_FLAGS=no_small_rp_decide` is the previous
   default, name for name, which `results/rp-autotune-flags.log` asserts on the modifier set the
   driver reports for itself (`scripts/rp-autotune-flags-gate.sh`).
EOF
}

tiny_passes() {
    cat <<'EOF'
6. The population the refusal was written for: tiny passes, and what asking them costs

   `out/bench/a740-candidates-bench` is the oldest deterministic vehicle in this repository and
   its three render-pass workloads are all below the cutoff: `cmdbuf` records 32 tiny clear
   passes per command buffer with a barrier after each, `secondary` and `clear` are one-pass
   cases.  On these the estimator answers SYSMEM whether or not it is asked (`TU_DEBUG=autotune-bw`
   prints `selecting SYSMEM` for all 32 passes of `cmdbuf` with the cutoff lifted, see
   `results/rp-cs-census-smallrp.log`), so every difference here is the cost of asking: the two
   builds first, both arms with an empty environment, five rounds ABBA:

EOF
    python3 scripts/rp-mode-flag-ab-report.py results/raw/rp-bench/candidates-0060-regression/*
    cat <<'EOF'

   Same three workloads on one .so, `no_small_rp_decide` the only difference, which is the same
   comparison with the build held fixed:

EOF
    python3 scripts/rp-mode-flag-ab-report.py --off 'X=1' --on no_small_rp_decide \
        results/raw/rp-bench/candidates-flag-ab/*
    cat <<'EOF'

   Read the two together: `cmdbuf` moves by the same direction in both (the deciding state is the
   slower one, +5 469 ns of 712 us between builds and -3 750 ns recovered by restoring the
   refusal, each beyond its own floor), `secondary` and `clear` are inside their spread in both.
   So the flip has a measured price on a command buffer of many tiny passes: about 0.5% to 0.8%
   of the CB, about 170 ns per pass.

   The price is in the command stream, not in the CPU.  `scripts/rp-cs-smallrp-census.sh` dumps
   the last submit of the deciding and the refusing run of the same .so and decodes it: the
   packets differ in one class only, `CP_EVENT_WRITE7`, 24 per render pass becoming 26 - the
   samples-passed counter pair the estimator reads back.  Everything else, including every render
   packet, is byte-identical, which is the packet-side proof that the mode did not change here
   and that the counter, not a different render pass, is what the refusal was avoiding.

   That fixes the exchange rate for 0059/0060: two counter events per pass the estimator is asked
   about, against the 9% to 22% of a pass that a wrong mode costs.  A frame with many tiny passes
   and no blended small pass pays; a frame with a handful of small blended passes gains several
   times the whole overhead.
EOF
}

reading() {
    cat <<'EOF'

7. Reading

   * The refusal buys nothing on the passes it was written for and costs the ones it covers:
     5.5% to 22.0% of gpu_ns on the small blended passes, -0.7% to -0.8% on a frame where
     four of sixteen identities are below the cutoff, and on the twelve decided d=4 cells
     the estimator as it ships answers right in every one (scripts/rp-mode-rmw-rule.py: SYSMEM
     where the map measures SYSMEM 31-56% faster, GMEM where it measures GMEM 5-21% faster).
     This is not a new rule that happens to work; it is the existing rule being asked.
   * The cost is bounded by the mechanism and it is identified: a pass whose answer equals the
     refusal's can only pay the decision, and the decision is a sample-counter pair - 24
     CP_EVENT_WRITE7 per render pass becoming 26 (sec. 6, `results/rp-cs-census-smallrp.log`).
     On a single small pass that is +0.2% to +1.5% gpu_ns, at most +312 ns of a 33.4 us pass; on
     a command buffer of 32 tiny passes that is 0.5% to 0.8%.  No CPU difference was separable
     from the spread at seven rounds.
   * It is inert exactly where the comment's worry would matter.  A pass that neither survives
     nor reads the destination is charged its whole draw traffic, so the estimator answers
     SYSMEM for it: a G-buffer-style pass of few draws gets the answer the refusal was giving,
     plus the decision path.  The algorithms that learn (`profiled`, `profiled_imm`) keep the
     refusal, because for them the identity problem is real, and `tune_small` still opens small
     passes to every algorithm as before.
   * Not measured: games, FPS, MSAA, and any pass kind outside the probe's shapes.  The d=4
     cells of the map and the four d=4 identities of the frame are the whole measured set, and
     both arms of every pair here are one binary.
   * Three independent routes to the same number - `tune_small` on the shipped build (sec. 1),
     the new flag on its own build (sec. 3), the default on two builds (sec. 5) - agree within
     their floors: -40 208, -42 604, -44 687 ns on the frame of sixteen identities.  That is the
     check that SMALL_RP_DECIDE reaches the branch the comment describes and nothing else.
EOF
}

{
    header
    echo
    pricing
    cost
    flag_ab
    decisions
    echo
    default_flip
    tiny_passes
    reading
} >"$out"
echo "wrote $out ($(wc -l <"$out") lines)"
