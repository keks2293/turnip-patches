#!/bin/bash
# Two builds of the driver against out/bench/a740-candidates-bench, in the default
# environment, one workload at a time and in ABBA order so drift is symmetric.
#
# The bench predates the rp-bench harness and takes its workload as an argument
# (cmdbuf, secondary, clear, and the rest), so it needs its own runner.  Its workloads
# are the ones whose render passes are all tiny - a repeated clear per command buffer,
# a secondary, a bare clear - which is exactly the population a draw-count cutoff
# treats differently, so it is the regression gate for anything that moves that cutoff
# (0059/0060: docs/a740-small-rp-autotune.md, docs/a740-code-audit-2026-12-01.md 12.24).
#
# Logs land in $OUTDIR/<workload>/r<N>-{baseline,candidate}.log - one directory per
# workload, which is the cell shape scripts/rp-mode-flag-ab-report.py reads.  Each run is
# wrapped by scripts/gpu-clock-wrap.py, so a below-top-clock run is visible, not silent.
#
#   BASE_ICD=$PWD/out/rmw-coalesce-default/freedreno_icd.hostout.json \
#   CAND_ICD=$PWD/out/small-rp-decide-default/freedreno_icd.hostout.json \
#   ROUNDS=5 OUTDIR=/tmp/opencode/rp-bench/candreg \
#     scripts/run-candidates-bench-ab.sh cmdbuf secondary clear
#
# BASE_ICD and CAND_ICD may be the same ICD, in which case BASE_ENV and CAND_ENV are the
# only difference - the shape that separates a mode change from the cost of deciding.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
base="${BASE_ICD:-$repo/out/rmw-coalesce-default/freedreno_icd.hostout.json}"
cand="${CAND_ICD:-$repo/out/small-rp-decide-default/freedreno_icd.hostout.json}"
bin="${BENCH:-$repo/out/bench/a740-candidates-bench}"
rounds="${ROUNDS:-5}"
base_env="${BASE_ENV:-}"
cand_env="${CAND_ENV:-}"
outdir="${OUTDIR:-/tmp/opencode/rp-bench/candreg}"
wrap=(python3 "$repo/scripts/gpu-clock-wrap.py")

[[ -x "$bin" ]] || { echo "bench not found: $bin" >&2; exit 1; }
[[ -f "$base" && -f "$cand" ]] || { echo "ICD missing" >&2; exit 1; }
mkdir -p "$outdir"

echo "bench=$bin rounds=$rounds"
echo "baseline=$(basename "$(dirname "$base")") candidate=$(basename "$(dirname "$cand")")"

for workload in "$@"; do
    dir="$outdir/$workload"
    mkdir -p "$dir"
    for ((r = 1; r <= rounds; r++)); do
        if ((r % 2 == 1)); then
            order=(candidate baseline)
        else
            order=(baseline candidate)
        fi
        for who in "${order[@]}"; do
            icd="$base"
            [[ "$who" == candidate ]] && icd="$cand"
            arm_env="$base_env"
            [[ "$who" == candidate ]] && arm_env="$cand_env"
            read -ra armenv <<< "$arm_env"
            log="$dir/r${r}-${who}.log"
            {
                echo "arm_env=${arm_env:-<none>}"
                echo "workload=$workload"
                "${wrap[@]}" env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
                    -u TU_AUTOTUNE_ALGO -u TU_AUTOTUNE_FLAGS -u TU_DEBUG \
                    VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
                    "${armenv[@]}" "$bin" "$workload"
            } >"$log"
            printf '%s r%s %-9s ' "$workload" "$r" "$who"
            grep -E '^(gpu_clock|gpu_ns)' "$log" | tr '\n' ' '
            echo
        done
    done
done

echo "raw logs: $outdir"
echo "report:   python3 $repo/scripts/rp-mode-flag-ab-report.py $outdir/*"
