#!/bin/bash
# Same-binary A/B of the four release-stack candidates that have no independent benchmark
# number, using the kill switch each one ships with.
#
# Both arms are out/p85, so the pair isolates the guarded code path and nothing else: no
# rebuild, no different tree, no different compiler output.  This is also the only honest way
# to price 0086 and 0074 - removing their patch files from the stack breaks 0087, whose
# tu_util hunks take their lines as context (see results/raw/arms-stack-minus.log), so a
# "stack minus" arm does not exist for them.
#
# Baseline arm = switch on (= the patch is off), candidate arm = default (= the patch is on),
# so the printed delta is what the patch contributes.
set -uo pipefail

repo=/var/home/armada/opencode/turnip-patches
icd=/var/home/armada/opencode/out/p85/freedreno_icd.hostout.json
bench=/var/home/armada/opencode/build/a740-rp-bench
raw=/var/home/armada/opencode/results/raw/rp-bench/p85-switches
cd "$repo"
export BENCH=$bench

[[ -f $icd ]] || { echo "no p85 ICD at $icd" >&2; exit 1; }
scripts/gpu-clock-pin.sh on
trap 'scripts/gpu-clock-pin.sh off >/dev/null 2>&1' EXIT

pair() {  # name base_env cand_env extra RP_* assignments
   local name=$1 benv=$2 cenv=$3; shift 3
   [[ -z "${ONLY:-}" || ",$ONLY," == *",$name,"* ]] || return 0
   echo "=== $name   base[$benv] vs cand[$cenv]  $*"
   env BASE_ICD=$icd CAND_ICD=$icd ENVNAME="p85/$name" OUTDIR=$raw/$name \
       BASE_ENV="$benv" CAND_ENV="$cenv" ROUNDS="${ROUNDS:-4}" \
       "$@" scripts/run-rp-bench-ab.sh > /tmp/opencode/switch-$name.log 2>&1
   echo "  rc=$?  $(grep -E '^  (gpu_ns|record_ns|cpu_ns)' /tmp/opencode/switch-$name.log | tail -1 | cut -c1-90)"
}

# 0059 + 0060: the estimator decides passes with fewer than five draws.  RP_DRAWS is ignored
# by shape 5 - its cells come from many_cell(), whose draw counts are 4/8/16/32 - so the two
# shape-5 pairs below are two runs of one command stream, not two cells.  Shape 2 and 3 do
# read RP_DRAWS, which is what makes d=8 there a control for the gate.
pair smallrp-s5-d4 TU_AUTOTUNE_FLAGS=no_small_rp_decide "" RP_SHAPE=5 RP_DRAWS=4 RP_W=1280 RP_H=720 RP_CYCLES=64
pair smallrp-s3-d4 TU_AUTOTUNE_FLAGS=no_small_rp_decide "" RP_SHAPE=3 RP_DRAWS=4 RP_W=1280 RP_H=720 RP_CYCLES=64
pair smallrp-s3-d8 TU_AUTOTUNE_FLAGS=no_small_rp_decide "" RP_SHAPE=3 RP_DRAWS=8 RP_W=1280 RP_H=720 RP_CYCLES=64
pair smallrp-s2-d4 TU_AUTOTUNE_FLAGS=no_small_rp_decide "" RP_SHAPE=2 RP_DRAWS=4 RP_W=1280 RP_H=720 RP_CYCLES=64
pair smallrp-s5-repeat TU_AUTOTUNE_FLAGS=no_small_rp_decide "" RP_SHAPE=5 RP_DRAWS=8 RP_W=1280 RP_H=720 RP_CYCLES=64

# 0086: an unsampled render pass skips the history the answer cannot use.
pair unsampled-s5 TU_DEBUG=no_unsampled_fast "" RP_SHAPE=5 RP_CYCLES=64
pair unsampled-s0 TU_DEBUG=no_unsampled_fast "" RP_SHAPE=0 RP_CYCLES=1200

# 0074: the samples metric is dropped where no draw can read the destination.  Shape 3 blends,
# so its gate never fires and that row is a control; shape 2 is the gate's shape at a
# resolution where one pass per frame is a small share of it.  0074's own -1.95% was measured
# on a five-pass deferred chain at 320x256 (results/samples-skip-rmw.log [4]), so that cell is
# run here too, otherwise the shipped line has never carried the claim.
pair samplesskip-s3 TU_DEBUG=no_samples_skip "" RP_SHAPE=3 RP_CYCLES=64
pair samplesskip-s2 TU_DEBUG=no_samples_skip "" RP_SHAPE=2 RP_CYCLES=64
pair samplesskip-s0-320x256-d8 TU_DEBUG=no_samples_skip "" RP_SHAPE=0 RP_DRAWS=8 RP_W=320 RP_H=256 RP_CYCLES=60

# 0092: bound samples by the static count while the counter is still empty.  Steady state
# only here: the cold-start gain is already priced in results/rp-cold-samples-bound-0092.log.
pair staticsamples-s3 TU_DEBUG=no_static_samples "" RP_SHAPE=3 RP_CYCLES=64
pair staticsamples-s5 TU_DEBUG=no_static_samples "" RP_SHAPE=5 RP_CYCLES=64

scripts/gpu-clock-pin.sh off >/dev/null
trap - EXIT
echo
python3 scripts/rp-ab-pair-summary.py $raw/* 2>&1 | tail -60
