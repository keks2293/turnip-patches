#!/bin/bash
# Deterministic A/B for the architecture-audit cmdbuf signal using only
# existing autotuner environment knobs. No driver patch and no semantic change.
#
# Variants:
#   default                  current policy (small RPs -> sysmem)
#   tune_small              TU_AUTOTUNE_FLAGS=tune_small, default bandwidth algo
#   profiled_tune_small     + TU_AUTOTUNE_ALGO=profiled
#   profiled_imm_tune_small + TU_AUTOTUNE_ALGO=profiled_imm
#   prefer_gmem_tune_small  upper bound through the autotune path
#
# Timing: 20 warmup + 200 timed iterations, CPU CLOCK_MONOTONIC_RAW around
# submit+wait, GPU timestamps via timestampPeriod. Order alternates and is
# reversed on even rounds. Synthetic ns only; no FPS claim.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
ICD="${ICD:-$REPO/out/gmem-alloc-base/freedreno_icd.hostout.json}"
BENCH="${BENCH:-$REPO/out/bench/a740-candidates-bench}"
OUTDIR="${OUTDIR:-$REPO/results/raw/autotune-small-rp}"
ROUNDS="${ROUNDS:-4}"

mkdir -p "$OUTDIR"

names=(default tune_small profiled_tune_small profiled_imm_tune_small prefer_gmem_tune_small)
algos=("" "" profiled profiled_imm prefer_gmem)
flags=("" tune_small tune_small tune_small tune_small)

run() {
   local name="$1" algo="$2" flag="$3" workload="$4" round="$5"
   local log="$OUTDIR/timing-$workload-r${round}-$name.log"
   local -a env_args=(-u VK_DRIVER_FILES -u VK_ICD_FILENAMES -u TU_DEBUG
                      -u TU_AUTOTUNE_ALGO -u TU_AUTOTUNE_FLAGS)
   [ -n "$algo" ] && env_args+=("TU_AUTOTUNE_ALGO=$algo")
   [ -n "$flag" ] && env_args+=("TU_AUTOTUNE_FLAGS=$flag")
   env "${env_args[@]}" \
      VK_DRIVER_FILES="$ICD" VK_ICD_FILENAMES="$ICD" \
      "$BENCH" "$workload" > "$log" 2>&1
   printf '%s r%s %s ' "$workload" "$round" "$name"
   grep -E '^(cpu_ns|gpu_ns)' "$log" | tr '\n' ' '
   echo
}

for workload in cmdbuf secondary clear; do
   for ((round = 1; round <= ROUNDS; round++)); do
      if (( round % 2 == 1 )); then
         idx=("${!names[@]}")
      else
         idx=()
         for ((i = ${#names[@]} - 1; i >= 0; i--)); do idx+=("$i"); done
      fi
      for i in "${idx[@]}"; do
         run "${names[$i]}" "${algos[$i]}" "${flags[$i]}" "$workload" "$round"
      done
   done
done

echo "raw logs: $OUTDIR"
