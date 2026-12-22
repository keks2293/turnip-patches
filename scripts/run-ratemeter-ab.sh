#!/usr/bin/env bash
# Alternate gpu-ratemeter runs across driver arms with the GPU clock pinned.
#
# gpu-ratemeter (https://gitlab.freedesktop.org/mesa/gpu-ratemeter) is the
# independent cross-driver check required by AGENTS.md: a performance claim or
# MR price must not rest on this repo's synthetic benchmarks alone.
#
# Each arm is a directory holding a built ICD manifest + .so, as produced by
# scripts/build-candidate.sh (freedreno_icd.hostout.json). The first arm is the
# baseline; the rest are candidates. For every test the arms run in rotating
# order, one discarded warmup round first (shader-cache cold start), then R
# measured rounds; round parity flips the order so a drifting clock or thermal
# state cannot land on one arm systematically.
#
# Usage:
#   ARMS="base:out/mr-base 47704:out/mr47704" \
#   TESTS="pix latency" ROUNDS=3 OUTDIR=results/raw/ratemeter/47704 \
#     scripts/run-ratemeter-ab.sh
#
# Env:
#   ARMS    space-separated "name:dir" pairs, first is the baseline (required)
#   TESTS   gpu-ratemeter test names, default "pix prim imgbw bufbw latency cs_launch"
#   ROUNDS  measured rounds per test (default 2)
#   FREQ    -freq value in MHz for per-clock reporting (default 680, the pinned top)
#   OUTDIR  raw log directory (default results/raw/ratemeter/run)
#   PIN     1 to pin/unpin the GPU clock around the whole run (default 1)
#   RATEMETER  path to the gpu-ratemeter binary
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
arms_spec="${ARMS:?ARMS=\"name:dir name:dir ...\" required, first is baseline}"
tests="${TESTS:-pix prim imgbw bufbw latency cs_launch}"
rounds="${ROUNDS:-2}"
freq="${FREQ:-680}"
outdir="${OUTDIR:-$repo/results/raw/ratemeter/run}"
pin="${PIN:-1}"
ratemeter="${RATEMETER:-/var/home/armada/opencode/out/ratemeter/gpu-ratemeter}"

[[ -x "$ratemeter" ]] || { echo "gpu-ratemeter binary not found: $ratemeter" >&2; exit 1; }

names=(); dirs=()
for spec in $arms_spec; do
    names+=("${spec%%:*}"); dirs+=("$repo/${spec#*:}")
done
for d in "${dirs[@]}"; do
    [[ -f "$d/freedreno_icd.hostout.json" ]] || { echo "no ICD manifest in $d" >&2; exit 1; }
done

if [[ "$pin" == 1 ]]; then
    "$repo/scripts/gpu-clock-pin.sh" on
    trap '"$repo/scripts/gpu-clock-pin.sh" off' EXIT
fi

mkdir -p "$outdir"
echo "== arms: ${names[*]}"
echo "== tests: $tests, rounds: $rounds, freq: $freq, outdir: $outdir"

for test in $tests; do
    # -freq is only accepted by pix and prim (gpu-ratemeter option table).
    freq_args=()
    case " $test " in *pix*|*prim*) freq_args+=("-freq=$freq") ;; esac
    # Warmup round, discarded: first run compiles the whole shader set.
    for i in "${!names[@]}"; do
        icd="${dirs[$i]}/freedreno_icd.hostout.json"
        echo "-- warmup $test ${names[$i]}"
        env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
            VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
            "$ratemeter" "${freq_args[@]+"${freq_args[@]}"}" "vk.$test" \
            > "$outdir/$test.warmup-${names[$i]}.log" 2>&1 || \
            echo "   warmup $test ${names[$i]} FAILED (see log)"
    done
    for ((r = 1; r <= rounds; r++)); do
        for ((k = 0; k < ${#names[@]}; k++)); do
            i=$(( (k + r - 1) % ${#names[@]} ))   # rotate order each round
            icd="${dirs[$i]}/freedreno_icd.hostout.json"
            log="$outdir/$test.r${r}-${names[$i]}.log"
            echo "-- round $r $test ${names[$i]}"
            env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
                VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
                "$ratemeter" "${freq_args[@]+"${freq_args[@]}"}" "vk.$test" > "$log" 2>&1 || \
                echo "   $test r$r ${names[$i]} FAILED (see log)"
        done
    done
done

echo "raw logs: $outdir"