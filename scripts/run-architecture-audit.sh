#!/bin/bash
# Architecture audit for A740/gen2:
#   1. collect TU_DEBUG=arch_audit,gmem_alloc_census decision logs with the
#      diagnostic driver;
#   2. run deterministic forced-mode timing rounds with the clean base driver.
#
# Timing uses the existing a740-candidates-bench: 20 warmup + 200 timed
# iterations, CPU submit+wait via CLOCK_MONOTONIC_RAW, GPU timestamp queries
# converted with timestampPeriod. This script reports raw per-round summaries;
# it does not produce an FPS claim.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
CLEAN_ICD="${CLEAN_ICD:-$REPO/out/gmem-alloc-base/freedreno_icd.hostout.json}"
DIAG_ICD="${DIAG_ICD:-$REPO/out/arch-audit/freedreno_icd.hostout.json}"
BENCH="${BENCH:-$REPO/out/bench/a740-candidates-bench}"
OUTDIR="${OUTDIR:-$REPO/results/raw/architecture-audit}"
ROUNDS="${ROUNDS:-4}"

mkdir -p "$OUTDIR"

run_bench() {
   local icd="$1" workload="$2" debug="$3" log="$4"
   if [ -n "$debug" ]; then
      env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
         TU_DEBUG="$debug" \
         VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
         "$BENCH" "$workload" > "$log" 2>&1
   else
      env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES -u TU_DEBUG \
         VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
         "$BENCH" "$workload" > "$log" 2>&1
   fi
}

echo "== decision census"
for workload in clear secondary cmdbuf; do
   echo "-- $workload"
   run_bench "$DIAG_ICD" "$workload" \
      "arch_audit,gmem_alloc_census" "$OUTDIR/diag-$workload.log"
   grep 'TU: arch_audit render' "$OUTDIR/diag-$workload.log" | sort | uniq -c || true
   grep 'TU: arch_audit hw' "$OUTDIR/diag-$workload.log" | sort | uniq -c || true
   grep 'TU: arch_audit attachment' "$OUTDIR/diag-$workload.log" | sort | uniq -c || true
done

modes=(default gmem sysmem gmem_fdm nobin forcebin unaligned_store)
debugs=("" gmem sysmem gmem,fdm nobin forcebin unaligned_store)

echo "== forced-mode timing (clean driver)"
for workload in clear secondary cmdbuf; do
   for ((round = 1; round <= ROUNDS; round++)); do
      if (( round % 2 == 1 )); then
         indices=("${!modes[@]}")
      else
         indices=()
         for ((i = ${#modes[@]} - 1; i >= 0; i--)); do indices+=("$i"); done
      fi
      for i in "${indices[@]}"; do
         mode="${modes[$i]}"
         debug="${debugs[$i]}"
         log="$OUTDIR/timing-$workload-r${round}-$mode.log"
         run_bench "$CLEAN_ICD" "$workload" "$debug" "$log"
         printf '%s r%s %s ' "$workload" "$round" "$mode"
         grep -E '^(cpu_ns|gpu_ns)' "$log" | tr '\n' ' '
         echo
      done
   done
done

echo "raw logs: $OUTDIR"
