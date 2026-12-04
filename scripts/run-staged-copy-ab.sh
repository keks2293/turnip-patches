#!/usr/bin/env bash
# Deterministic A/B for multi-region staged vkCmdCopyImage2 batching.
# BASE_ICD/CAND_ICD differ only in the tu_clear_blit.cc staging path.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BASE_ICD="${BASE_ICD:-$REPO/out/gmem-alloc-base/freedreno_icd.hostout.json}"
CAND_ICD="${CAND_ICD:-$REPO/out/staged-copy-batch/freedreno_icd.hostout.json}"
BENCH="${BENCH:-$REPO/out/bench/a740-staged-copy-batch}"
OUTDIR="${OUTDIR:-$REPO/results/raw/bench/staged-copy-batch}"
ROUNDS="${ROUNDS:-4}"
GRIDS="${GRIDS:-4 8}"

mkdir -p "$OUTDIR"

run() {
   local name="$1" icd="$2" grid="$3" round="$4"
   local log="$OUTDIR/g${grid}-r${round}-${name}.log"
   env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES -u TU_DEBUG \
      GRID="$grid" \
      VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
      "$BENCH" > "$log" 2>&1
   printf 'g%s r%s %s ' "$grid" "$round" "$name"
   grep -E '^(gpu_ns|cpu_ns)' "$log" | tr '\n' ' '
   echo
}

for grid in $GRIDS; do
   for ((round = 1; round <= ROUNDS; round++)); do
      if (( round % 2 == 1 )); then
         order=(base cand)
      else
         order=(cand base)
      fi
      for who in "${order[@]}"; do
         if [[ "$who" == cand ]]; then
            icd="$CAND_ICD"
         else
            icd="$BASE_ICD"
         fi
         run "$who" "$icd" "$grid" "$round"
      done
   done
done

echo "raw logs: $OUTDIR"
