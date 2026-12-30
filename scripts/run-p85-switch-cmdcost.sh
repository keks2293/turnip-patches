#!/bin/bash
# CPU-side pricing of the release-stack kill switches: recording cost per command, one library
# on both sides.  tests/a740-cmd-cost-bench.c never submits, so this is the instrument for the
# claims a GPU timer cannot see (0086 skips work on the CPU, 0074 stops programming a counter).
#
#   ROUNDS=8 scripts/run-p85-switch-cmdcost.sh
set -uo pipefail

repo=/var/home/armada/opencode/turnip-patches
icd=${ICD:-/var/home/armada/opencode/out/p85/freedreno_icd.hostout.json}
raw=${OUTDIR:-/var/home/armada/opencode/results/raw/cmd-cost/p85-switches}
cd "$repo"
export BENCH=/var/home/armada/opencode/build/a740-cmd-cost-bench

pair() {  # name base_env cand_env CCB_KIND=...
   local name=$1 benv=$2 cenv=$3; shift 3
   [[ -z "${ONLY:-}" || ",$ONLY," == *",$name,"* ]] || return 0
   echo "=== $name  base[$benv] vs cand[$cenv]  $*"
   BASE_ICD=$icd CAND_ICD=$icd BASE_ENV="$benv" CAND_ENV="$cenv" \
   ROUNDS="${ROUNDS:-6}" CCB_ITERS="${CCB_ITERS:-600}" \
   OUTDIR=$raw/$name env "$@" scripts/run-cmd-cost-ab.sh > /tmp/opencode/cmdcost-$name.log 2>&1
   echo "  rc=$?"
   sed -n '/^kind/,/^$/p' /tmp/opencode/cmdcost-$name.log | tail -12
}

# 0059 + 0060 add a CP_EVENT_WRITE7 pair to every pass that is decided instead of refused.
pair renderpass-smallrp TU_AUTOTUNE_FLAGS=no_small_rp_decide "" CCB_KIND=renderpass
pair renderpass_draws-smallrp TU_AUTOTUNE_FLAGS=no_small_rp_decide "" CCB_KIND=renderpass_draws

# 0086: an unsampled pass answers from the model without touching history.
pair renderpass-unsampled TU_DEBUG=no_unsampled_fast "" CCB_KIND=renderpass
pair renderpass_draws-unsampled TU_DEBUG=no_unsampled_fast "" CCB_KIND=renderpass_draws

# 0074: the samples counter is not programmed where no draw reads the destination.
pair renderpass-skip TU_DEBUG=no_samples_skip "" CCB_KIND=renderpass
pair renderpass_big-skip TU_DEBUG=no_samples_skip "" CCB_KIND=renderpass_big

# 0092: only the cold answer changes, so steady-state recording should not move at all.
pair renderpass-static TU_DEBUG=no_static_samples "" CCB_KIND=renderpass
echo "== done"
