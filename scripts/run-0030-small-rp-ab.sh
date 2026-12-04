#!/bin/bash
# Deterministic A/B for patch 0030: profiled algos imply small-RP tuning.
# Base and candidate differ only in tu_autotune.cc small-RP gate.
# Variants use TU_AUTOTUNE_ALGO=profiled without TU_AUTOTUNE_FLAGS=tune_small.
# Default-env controls verify that the patch changes no default behaviour.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BASE_ICD="${BASE_ICD:-$REPO/out/gmem-alloc-base/freedreno_icd.hostout.json}"
CAND_ICD="${CAND_ICD:-$REPO/out/small-rp-profiled/freedreno_icd.hostout.json}"
BENCH="${BENCH:-$REPO/out/bench/a740-candidates-bench}"
OUTDIR="${OUTDIR:-$REPO/results/raw/bench/0030-small-rp}"
ROUNDS="${ROUNDS:-4}"

mkdir -p "$OUTDIR"

names=(base_profiled cand_profiled base_default cand_default)
icds=("$BASE_ICD" "$CAND_ICD" "$BASE_ICD" "$CAND_ICD")
algos=(profiled profiled "" "")

run() {
   local name="$1" icd="$2" algo="$3" workload="$4" round="$5"
   local log="$OUTDIR/timing-$workload-r${round}-$name.log"
   local -a env_args=(-u VK_DRIVER_FILES -u VK_ICD_FILENAMES -u TU_DEBUG
                      -u TU_AUTOTUNE_ALGO -u TU_AUTOTUNE_FLAGS)
   [ -n "$algo" ] && env_args+=("TU_AUTOTUNE_ALGO=$algo")
   env "${env_args[@]}" \
      VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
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
         run "${names[$i]}" "${icds[$i]}" "${algos[$i]}" "$workload" "$round"
      done
   done
done

echo "raw logs: $OUTDIR"
