#!/bin/bash
# What does one bandwidth decision cost the host, piece by piece?
#
# Dropping 0059/0060/0073 (patches/dropped/, combined candidate 0094) left the reason open:
# deciding a small pass is worth -3.09% at three draws and -11.06% at four, but it costs
# +729 ns at one draw and +1 068 ns at two, where the estimator answers SYSMEM anyway
# (results/smallrp-cutoff-0059.log).  So the question for the trio's future is not whether the
# answer is good - it is why the decision is ~1-3 us of host time when the model itself is a
# handful of integer terms.
#
# out/smallrp-cost is the candidate's own code (patches/candidate/0094, tree smallrp-cand)
# plus patches/diag/0043-small-rp-decide-cost-probes.patch, which puts one TU_DEBUG arm around
# each piece of the path, in the order the path runs them:
#
#   probe_decide_refuse    the upstream refusal (nothing of the decision runs)
#   probe_decide_no_key    the per-command-buffer salt map is skipped (rp_key, no XXH3, no map)
#   probe_decide_no_hist   key only, then model() with mean_samples 0 - no history, no entry
#   probe_decide_no_entry  key and history, the shipped decision, no rp_entry: no GPU space,
#                          no samples counter, no autotune packets at the pass boundaries
#   probe_decide_no_model  everything including the entry, answer fixed to SYSMEM: model() is
#                          the remainder
#
# Adjacent differences are the piece prices: all - no_entry is the entry with its counter and
# packets, no_entry - no_hist is the history, all - no_key is the salt map, all - no_model is
# the arithmetic, all - refuse is the whole decision and should reproduce
# results/smallrp-cutoff-0059.log.
#
# The arms do not return the shipped mode (a probe fixes or re-derives it), so they are prices,
# not decisions.  The table is therefore read in the cells where the shipped answer is SYSMEM
# anyway - shape 3 at one and two draws, per results/smallrp-decide-log - so every arm emits
# the same render mode and a difference can only be host work.  s3-d4 is reported too, and there
# the arms do disagree, so its numbers are marked and not summed with the rest.
#
# Same binary every arm, ABBA per round, clock pinned.  One GPU workload at a time.
set -uo pipefail

repo=/var/home/armada/opencode/turnip-patches
icd=/var/home/armada/opencode/out/smallrp-cost/freedreno_icd.hostout.json
p85=/var/home/armada/opencode/out/p85/freedreno_icd.hostout.json
bench=/var/home/armada/opencode/build/a740-rp-bench
raw=/var/home/armada/opencode/results/raw/rp-bench/smallrp-cost
cd "$repo"
export BENCH=$bench

[[ -f $icd ]] || { echo "no probe build at $icd" >&2; exit 1; }
scripts/gpu-clock-pin.sh on
trap 'scripts/gpu-clock-pin.sh off >/dev/null 2>&1' EXIT

pair() {  # name cand_env RP_* assignments
   local name=$1; shift
   local cand=$1; shift
   echo "=== $name  decide vs $cand  $*"
   env BASE_ICD=$icd CAND_ICD=$icd ENVNAME="smallrp-cost/$name" OUTDIR=$raw/$name \
       BASE_ENV="" CAND_ENV="$cand" \
       ROUNDS="${ROUNDS:-4}" "$@" scripts/run-rp-bench-ab.sh \
       > /tmp/opencode/smallrp-cost-$name.log 2>&1
   echo "  rc=$?  $(grep -E '^  gpu_ns' /tmp/opencode/smallrp-cost-$name.log | tail -1 | cut -c1-96)"
}

# Guard: the probe build at its own default is the candidate, or every number below is a
# difference between two trees rather than between two arms.
echo "=== default-vs-p85  out/smallrp-cost with no TU_DEBUG vs out/p85  (expect flat)"
env BASE_ICD=$p85 CAND_ICD=$icd ENVNAME="smallrp-cost/default-vs-p85" \
    OUTDIR=$raw/default-vs-p85 ROUNDS="${ROUNDS:-4}" \
    RP_SHAPE=3 RP_DRAWS=4 RP_W=1280 RP_H=720 RP_CYCLES=128 \
    scripts/run-rp-bench-ab.sh > /tmp/opencode/smallrp-cost-default-vs-p85.log 2>&1
echo "  rc=$?  $(grep -E '^  gpu_ns' /tmp/opencode/smallrp-cost-default-vs-p85.log | tail -1 | cut -c1-96)"

# Guard: inside this one binary, refusing must reproduce the decision it removes.
pair guard-refuse TU_DEBUG=probe_decide_refuse RP_SHAPE=3 RP_DRAWS=4 RP_W=1280 RP_H=720 RP_CYCLES=128
# Control: same env both arms, the floor of the instrument.
pair control-self "" RP_SHAPE=3 RP_DRAWS=4 RP_W=1280 RP_H=720 RP_CYCLES=128

for cell in "s3-d1 RP_SHAPE=3 RP_DRAWS=1" "s3-d2 RP_SHAPE=3 RP_DRAWS=2" \
            "s3-d4 RP_SHAPE=3 RP_DRAWS=4"; do
   set -- $cell
   name=$1; shift
   for arm in TU_DEBUG=probe_decide_refuse TU_DEBUG=probe_decide_no_key \
              TU_DEBUG=probe_decide_no_hist TU_DEBUG=probe_decide_no_entry \
              TU_DEBUG=probe_decide_no_model; do
      short=${arm#TU_DEBUG=}
      pair "$name-$short" "$arm" "$@" RP_W=1280 RP_H=720 RP_CYCLES=128
   done
done

scripts/gpu-clock-pin.sh off >/dev/null
trap - EXIT
echo
python3 scripts/rp-ab-pair-summary.py $raw/* 2>&1 | tail -60
