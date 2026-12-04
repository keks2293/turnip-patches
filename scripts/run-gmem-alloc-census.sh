#!/bin/bash
# Run the deterministic candidate benchmark with the diagnostic driver's
# TU_DEBUG=gmem_alloc_census. The dump is emitted from
# tu_render_pass_gmem_config() and describes the GMEM block allocation for
# every layout of each created render pass.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
ICD="${ICD:-$REPO/out/gmem-alloc-diag/freedreno_icd.hostout.json}"
BENCH="${BENCH:-$REPO/out/bench/a740-candidates-bench}"
OUTDIR="${OUTDIR:-$REPO/results/raw/gmem-alloc-census}"

mkdir -p "$OUTDIR"

for workload in clear i2b secondary cmdbuf; do
   echo "== $workload"
   env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
      TU_DEBUG=gmem_alloc_census \
      VK_DRIVER_FILES="$ICD" VK_ICD_FILENAMES="$ICD" \
      "$BENCH" "$workload" > "$OUTDIR/$workload.log" 2>&1
   grep 'TU: gmem_alloc_census' "$OUTDIR/$workload.log" | sort | uniq -c || true
   grep -E '^(cpu_ns|gpu_ns|verify=)' "$OUTDIR/$workload.log" || true
done

echo "raw logs: $OUTDIR"
