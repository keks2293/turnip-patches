#!/usr/bin/env bash
# Alternate candidate/baseline runs of the deterministic Vulkan benchmark.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
bin="${BENCH_BIN:-$repo/out/bench/a740-candidates-bench}"
cand="${CAND_ICD:-$repo/out/a740-opt-no0009/freedreno_icd.hostout.json}"
base="${BASE_ICD:-$repo/out/ship-no0009/freedreno_icd.hostout.json}"
workload="${WORKLOAD:-clear}"
envname="${ENVNAME:-default}"
debug="${TU_DEBUG:-}"
rounds="${ROUNDS:-2}"
outdir="${OUTDIR:-$repo/results/raw/bench/$envname-$workload}"

[[ -x "$bin" ]] || { echo "bench binary not found: $bin" >&2; exit 1; }
[[ -f "$cand" && -f "$base" ]] || { echo "candidate or baseline ICD missing" >&2; exit 1; }
mkdir -p "$outdir"

for ((r = 1; r <= rounds; r++)); do
    if ((r % 2 == 1)); then
        order=(candidate baseline)
    else
        order=(baseline candidate)
    fi
    for who in "${order[@]}"; do
        if [[ "$who" == candidate ]]; then
            icd="$cand"
        else
            icd="$base"
        fi
        log="$outdir/r${r}-${who}.log"
        echo "== $envname/$workload round $r $who"
        env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
            TU_DEBUG="$debug" \
            VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
            "$bin" "$workload" > "$log"
        head -3 "$log" | tail -2
    done
done

echo "raw logs: $outdir"
