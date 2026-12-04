#!/bin/bash
# Run the deterministic candidate benchmark with the diagnostic driver's
# TU_DEBUG=wfi_census. Summarize both the bit-request reasons in
# tu_flush_for_stage() and the packets actually emitted by tu_cs_emit_wfi() /
# tu6_emit_flushes().
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
ICD="${ICD:-$REPO/out/wfi-census/freedreno_icd.hostout.json}"
BENCH="${BENCH:-$REPO/out/bench/a740-candidates-bench}"
OUTDIR="${OUTDIR:-$REPO/results/raw/wfi-census}"

mkdir -p "$OUTDIR"

for workload in clear i2b secondary cmdbuf; do
   echo "== $workload"
   env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
      TU_DEBUG=wfi_census \
      VK_DRIVER_FILES="$ICD" VK_ICD_FILENAMES="$ICD" \
      "$BENCH" "$workload" > "$OUTDIR/$workload.log" 2>&1
   grep -o 'reason=[a-z-]*' "$OUTDIR/$workload.log" | sort | uniq -c || true
   grep -o 'wfi_emit site=[a-z_:]* kind=[a-z_]*' "$OUTDIR/$workload.log" | sort | uniq -c || true
   grep -E '^(cpu_ns|gpu_ns|verify=)' "$OUTDIR/$workload.log" || true
done

echo "raw logs: $OUTDIR"
