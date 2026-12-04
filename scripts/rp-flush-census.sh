#!/bin/bash
# Packet/flush census of the renderpass vehicle, counted by difference.
#
# The 0027 diagnostic driver (patches/diag/0027-wfi-census.patch, out/wfi-census) logs
# every WFI it emits and every flush request it turns into one:
#
#   TU: wfi_emit site=<where> kind=<wfi|wait_for_br|slice_fence>
#   TU: wfi_census site=<where> reason=<why> src=<stage> dst=<stage> by_region=<0|1>
#
# That closed the full-WFI question for the candidate bench (results/wfi-census.log), which
# runs clears, blits, secondary buffers and a command-buffer workload.  None of those is a
# workload that *renders passes in a loop*, which is what a game does and what
# tests/a740-rp-bench.c is.  This script runs the census on that vehicle.
#
# Counts are taken by difference: the log of a run of N cycles contains the setup of the
# first cycle (pipeline creation, shader uploads, the first submission), so the interesting
# number is (total(6) - total(1)) / 5, the marginal cost of one more frame.  Both runs are
# therefore required and both are kept.
#
# Usage:
#   ICD=out/wfi-census/freedreno_icd.hostout.json scripts/rp-flush-census.sh
#   SHAPES="0 1" MODES="prefer_gmem" scripts/rp-flush-census.sh
#
# One GPU workload at a time.  No GPU-time claim is made here: this counts packets.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
icd="${ICD:-$repo/out/wfi-census/freedreno_icd.hostout.json}"
bin="${RP_BIN:-/var/home/armada/opencode/build/a740-rp-bench}"
shapes="${SHAPES:-0 2 3}"
modes="${MODES:-default prefer_gmem prefer_sysmem}"
outdir="${OUTDIR:-$repo/results/raw/rp-bench/flush-census}"

[[ -f "$icd" ]] || { echo "census ICD missing: $icd" >&2; exit 1; }
mkdir -p "$outdir"

for shape in $shapes; do
    for mode in $modes; do
        for cycles in 1 6; do
            cell="s${shape}-${mode}-c${cycles}"
            algo=()
            [[ "$mode" == "default" ]] || algo=("TU_AUTOTUNE_ALGO=$mode")
            env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
                VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
                TU_DEBUG=wfi_census RP_SHAPE="$shape" RP_CYCLES="$cycles" \
                "${algo[@]}" \
                "$bin" > "$outdir/$cell.stdout" 2> "$outdir/$cell.log"
            echo "$cell $(grep -c 'TU: wfi' "$outdir/$cell.log") wfi lines"
        done
    done
done
echo "DONE flush census -> $outdir"
