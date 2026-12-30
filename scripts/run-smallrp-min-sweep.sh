#!/bin/bash
# What is one bandwidth decision worth, per draw count?
#
# 0059 + 0060 lift the upstream "too few draws to tune" refusal (drawcall_count < 5) for
# the bandwidth estimator, so a pass of 1..4 draws is decided and pays for the samples
# counter that decision needs: +2969 ns per cycle of vkCmdEndRendering on the shipped
# line (results/p85-switch-matrix.log [1]).  The only refused draw count that record has
# a GPU number for is four, so "lift the whole cutoff" was never compared with "lift it
# from the draw count where the answer starts to move".
#
# out/smallrp-min is the p85 line plus a diag knob, TU_SMALL_RP_DECIDE_MIN=M, that keeps
# the refusal for 0 < drawcall_count < M when the bandwidth estimator is what answers
# (M=1 is the shipped full lift, M=5 the upstream refusal) and lifts a draw-free pass at
# every M - that one is 0073's fast path, which emits no counter and is therefore not
# part of this question.  In a cell whose passes all have the same draw count d, an arm
# with M <= d decides and an arm with M > d refuses, so two runs of one library are the
# whole question at that d, and the deltas across d are what a cutoff is chosen from.
#
# Cells, all at 1280x720: shape 3 is the blended pass (colour LOADED, GMEM is faster in
# every cell of the mode map, so it is the shape a lift can win on); shape 2 is cleared
# and stored (SYSMEM faster in every mapped cell, so whatever it costs is pure price);
# shape 0 is the deferred chain.  s3-d6 is the control - every M decides at six draws,
# so its delta is the floor of the instrument and nothing else.
#
# Same binary both arms, ABBA per round, clock pinned.  One GPU workload at a time.
set -uo pipefail

repo=/var/home/armada/opencode/turnip-patches
icd=/var/home/armada/opencode/out/smallrp-min/freedreno_icd.hostout.json
p85=/var/home/armada/opencode/out/p85/freedreno_icd.hostout.json
bench=/var/home/armada/opencode/build/a740-rp-bench
raw=/var/home/armada/opencode/results/raw/rp-bench/smallrp-min
cd "$repo"
export BENCH=$bench

[[ -f $icd ]] || { echo "no knob build at $icd" >&2; exit 1; }
scripts/gpu-clock-pin.sh on
trap 'scripts/gpu-clock-pin.sh off >/dev/null 2>&1' EXIT

pair() {  # name extra RP_* assignments
   local name=$1; shift
   echo "=== $name  refuse[M=5] vs decide[M=1]  $*"
   env BASE_ICD=$icd CAND_ICD=$icd ENVNAME="smallrp-min/$name" OUTDIR=$raw/$name \
       BASE_ENV="TU_SMALL_RP_DECIDE_MIN=5" CAND_ENV="TU_SMALL_RP_DECIDE_MIN=1" \
       ROUNDS="${ROUNDS:-4}" "$@" scripts/run-rp-bench-ab.sh \
       > /tmp/opencode/smallrp-$name.log 2>&1
   local rc=$?
   echo "  rc=$rc  $(grep -E '^  gpu_ns' /tmp/opencode/smallrp-$name.log | tail -1 | cut -c1-100)"
   return $rc
}

# The knob build has to be the shipped line at its own default, or every number below
# is a difference between two trees rather than between two decisions.
echo "=== knob-default-vs-p85  out/smallrp-min at M=1 vs out/p85  (expect flat)"
env BASE_ICD=$p85 CAND_ICD=$icd ENVNAME="smallrp-min/knob-default-vs-p85" \
    OUTDIR=$raw/knob-default-vs-p85 ROUNDS="${ROUNDS:-4}" \
    RP_SHAPE=3 RP_DRAWS=4 RP_W=1280 RP_H=720 RP_CYCLES=128 \
    scripts/run-rp-bench-ab.sh > /tmp/opencode/smallrp-knob-default-vs-p85.log 2>&1
echo "  rc=$?  $(grep -E '^  gpu_ns' /tmp/opencode/smallrp-knob-default-vs-p85.log | tail -1 | cut -c1-100)"

# The guard: four blended draws is the cell results/p85-switch-matrix.log measures at
# -7.3% through the kill switch.  If the knob cannot reproduce that, it is not refusing
# what it says it refuses and the rest of the sweep would be measuring one binary.
pair s3-d4 RP_SHAPE=3 RP_DRAWS=4 RP_W=1280 RP_H=720 RP_CYCLES=128
guard=$(python3 - "$raw/s3-d4" <<'PY'
import os, re, statistics, sys
def med(d, who):
    v = []
    for f in sorted(os.listdir(d)):
        if f.endswith(".log") and who in f:
            h = re.search(r"^gpu_ns\s+median=(\d+)", open(os.path.join(d, f)).read(), re.M)
            if h:
                v.append(int(h.group(1)))
    return statistics.median(v) if v else None
b, c = med(sys.argv[1], "baseline"), med(sys.argv[1], "candidate")
print("nan" if not b or not c else f"{(c - b) / b * 100:.2f}")
PY
)
echo "  guard: s3-d4 decide-vs-refuse = ${guard}% (the kill switch says -7.3)"
if [[ $guard == nan ]] || python3 -c "import sys; sys.exit(0 if abs(float('$guard')) > 1.0 else 1)"; then
   :
else
   echo "  the knob does not move the refusal; stopping before the sweep" >&2
   scripts/gpu-clock-pin.sh off >/dev/null 2>&1
   exit 1
fi

pair s3-d1 RP_SHAPE=3 RP_DRAWS=1 RP_W=1280 RP_H=720 RP_CYCLES=128
pair s3-d2 RP_SHAPE=3 RP_DRAWS=2 RP_W=1280 RP_H=720 RP_CYCLES=128
pair s3-d3 RP_SHAPE=3 RP_DRAWS=3 RP_W=1280 RP_H=720 RP_CYCLES=128
pair s2-d1 RP_SHAPE=2 RP_DRAWS=1 RP_W=1280 RP_H=720 RP_CYCLES=128
pair s2-d2 RP_SHAPE=2 RP_DRAWS=2 RP_W=1280 RP_H=720 RP_CYCLES=128
pair s2-d3 RP_SHAPE=2 RP_DRAWS=3 RP_W=1280 RP_H=720 RP_CYCLES=128
pair s2-d4 RP_SHAPE=2 RP_DRAWS=4 RP_W=1280 RP_H=720 RP_CYCLES=128
pair s0-d1 RP_SHAPE=0 RP_DRAWS=1 RP_W=1280 RP_H=720 RP_CYCLES=64
pair s0-d2 RP_SHAPE=0 RP_DRAWS=2 RP_W=1280 RP_H=720 RP_CYCLES=64
pair s0-d3 RP_SHAPE=0 RP_DRAWS=3 RP_W=1280 RP_H=720 RP_CYCLES=64
pair s0-d4 RP_SHAPE=0 RP_DRAWS=4 RP_W=1280 RP_H=720 RP_CYCLES=64
pair s3-d6-control RP_SHAPE=3 RP_DRAWS=6 RP_W=1280 RP_H=720 RP_CYCLES=128

scripts/gpu-clock-pin.sh off >/dev/null
trap - EXIT
echo
python3 scripts/rp-ab-pair-summary.py $raw/* 2>&1 | tail -80
