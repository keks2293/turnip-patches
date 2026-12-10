#!/usr/bin/env bash
# Paired A/B of the CPU-side record-cost census (tests/a740-cmd-cost-bench.c).
#
# run-ab-bench.sh scores GPU time: it reads gpu_ns and wraps every run with the clock rule.
# This bench never submits, so there is no GPU clock to hold and nothing for that wrapper to
# read, and its numbers are small enough that machine drift between two long single-arm runs
# is larger than the effect being measured - the first comparison of this kind showed every
# command kind about 10% slower on the arm that ran second, including kinds no patch could
# reach.  So the arms are interleaved per round in ABBA order and the score is the median of
# the per-round differences.
#
#   BASE_ICD=../out/p70/freedreno_icd.hostout.json CAND_ICD=../out/cand-0073/... \
#     scripts/run-cmd-cost-ab.sh
#
# Env: BENCH, BASE_ICD, CAND_ICD, ROUNDS (default 6), CORE (default 3: the bench is pinned so
# a migration cannot set the number), OUTDIR, and CCB_ITERS / CCB_PER_CB / CCB_REPEATS.
# BASE_ENV / CAND_ENV add per-arm environment, which is what makes the strongest arm pair - one
# `.so` on both sides and the only difference a `TU_DEBUG` knob - possible here too.  Set both
# ICDs to the same library for that.
#
# Each row carries the base arm's own min-to-max across rounds.  A delta inside that range is
# not a result (docs/a740-code-audit-2026-12-01.md 12.6).
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
bin="${BENCH:-$repo/../build/a740-cmd-cost-bench}"
base="${BASE_ICD:?BASE_ICD=<path to freedreno_icd json>}"
cand="${CAND_ICD:?CAND_ICD=<path to freedreno_icd json>}"
rounds="${ROUNDS:-6}"
core="${CORE:-3}"
iters="${CCB_ITERS:-2000}"
per_cb="${CCB_PER_CB:-20}"
reps="${CCB_REPEATS:-9}"
base_env="${BASE_ENV:-}"
cand_env="${CAND_ENV:-}"

[[ -x "$bin" ]] || { echo "bench binary not found: $bin" >&2; exit 1; }
[[ -f "$base" && -f "$cand" ]] || { echo "arm ICD missing" >&2; exit 1; }

outdir="${OUTDIR:-/tmp/opencode/cmd-cost-ab}"
mkdir -p "$outdir"

run() { # icd, per-arm env -> "kind=<name> <median>" lines
    taskset -c "$core" env VK_DRIVER_FILES="$1" ${2:-} \
        CCB_ITERS="$iters" CCB_PER_CB="$per_cb" CCB_REPEATS="$reps" \
        "$bin" | awk '/^kind=/ {name=$1; for (i = 1; i <= NF; i++) if ($i ~ /^median=/) {sub("median=", "", $i); print name, $i}}'
}

# ABBA: every second pair runs the opposite order, so a trend across rounds lands with the
# opposite sign in the two halves rather than on one arm.
declare -A vals
kinds=""
for ((r = 1; r <= rounds; r++)); do
    if (( r % 4 == 1 || r % 4 == 2 )); then pair=(base cand); else pair=(cand base); fi
    for arm in "${pair[@]}"; do
        icd="$base"; armenv="$base_env"
        if [[ "$arm" == cand ]]; then icd="$cand"; armenv="$cand_env"; fi
        out="$(run "$icd" "$armenv")"
        printf '%s\n' "$out" > "$outdir/round${r}-${arm}.txt"
        while read -r kind median; do
            [[ -n "${vals[$kind]:-}" ]] || kinds="$kinds $kind"
            vals[$kind]+=" $r:$arm=$median"
        done <<<"$out"
    done
done

med() { printf '%s\n' "$@" | sort -n | awk '{a[NR]=$1} END {if (!NR) print 0; else if (NR % 2) print a[(NR+1)/2]; else print (a[NR/2]+a[NR/2+1])/2}'; }
spread() { printf '%s\n' "$@" | sort -n | awk '{a[NR]=$1} END {if (NR < 2) print 0; else printf "%.1f", a[NR]-a[1]}'; }

echo "bench=$bin"
echo "base=$(basename "$(dirname "$base")") cand=$(basename "$(dirname "$cand")") rounds=$rounds order=ABBA pinned_cpu=$core"
echo "iters=$iters per_cb=$per_cb repeats=$reps"
printf 'kind                 base_ns   cand_ns  delta_ns  delta_pct  med_delta  base_minmax  per-round delta (cand-base)\n'
for kind in $kinds; do
    b=(); c=()
    declare -A rb=() rc=()
    for entry in ${vals[$kind]}; do
        rarm="${entry%%=*}"; v="${entry##*=}"
        r="${rarm%%:*}"; arm="${rarm##*:}"
        if [[ "$arm" == base ]]; then b+=("$v"); rb[$r]="$v"; else c+=("$v"); rc[$r]="$v"; fi
    done
    deltas=()
    for ((r = 1; r <= rounds; r++)); do
        [[ -n "${rb[$r]:-}" && -n "${rc[$r]:-}" ]] || continue
        deltas+=("$(awk -v x="${rc[$r]}" -v y="${rb[$r]}" 'BEGIN {printf "%.1f", x-y}')")
    done
    mb="$(med "${b[@]}")"; mc="$(med "${c[@]}")"
    d="$(awk -v x="$mc" -v y="$mb" 'BEGIN {printf "%.1f", x-y}')"
    dp="$(awk -v x="$mc" -v y="$mb" 'BEGIN {if (y) printf "%+.1f", 100*(x-y)/y; else print "n/a"}')"
    printf '%-20s %8.1f %8.1f %9s %7s %9s %11s  %s\n' "$kind" "$mb" "$mc" "$d" "$dp" \
        "$(med "${deltas[@]}")" "$(spread "${b[@]}")" "${deltas[*]}"
    unset rb rc
done
echo
echo "delta_ns is the difference of the two arms' medians; med_delta is the median of the"
echo "per-round differences, which is the number to read.  base_minmax is the base arm's own"
echo "min-to-max across rounds: a delta inside it is not a result."
