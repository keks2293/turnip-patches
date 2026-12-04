#!/bin/bash
# Driver-only controlled BO-count pressure probe for the msm submit path.
# Each run allocates N live device-memory BOs and submits one tiny fill-buffer
# command buffer.  The diagnostic driver logs the submit shape via TU_DEBUG=submit.
set -uo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
ICD="${ICD:-$REPO/out/submit-diag/freedreno_icd.hostout.json}"
BIN="${BIN:-$REPO/out/bench/a740-submit-pressure}"
OUTDIR="${OUTDIR:-$REPO/results/raw/submit-pressure}"
COUNTS="${COUNTS:-256 512 1024 1248 2048}"
BALLAST_SIZE="${BALLAST_SIZE:-65536}"
HOG_MIB="${HOG_MIB:-0}"
FEATURES="${FEATURES:-0}"

mkdir -p "$OUTDIR"

for n in $COUNTS; do
   log="$OUTDIR/bo-$n.log"
   timeout "${TIMEOUT:-120}" env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
      VK_DRIVER_FILES="$ICD" VK_ICD_FILENAMES="$ICD" \
      TU_DEBUG=submit TU_DBG_NO_VM_BIND=1 \
      "$BIN" "$n" "$BALLAST_SIZE" "$HOG_MIB" "$FEATURES" > "$log" 2>&1
   rc=$?
   printf 'bos=%-5s rc=%-2s ' "$n" "$rc"
   grep -E 'submit-diag|vkQueueSubmit failed|PASS:' "$log" | tail -3 | tr '\n' ' '
   echo
done

echo "raw logs: $OUTDIR"
