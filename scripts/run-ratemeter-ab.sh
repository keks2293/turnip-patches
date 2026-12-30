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
# A test name may carry a subtest regex, as gpu-ratemeter itself takes it
# ("api.test[.regex]", anchored at the subtest name): TESTS="imgbw.copy
# pix.noaa" runs the copy family of imgbw and the noaa slice of pix. Log
# filenames use the test token with dots replaced by underscores.
#
# Env:
#   ARMS    space-separated "name:dir" pairs, first is the baseline (required).  A
#           third field, "name:dir:VAR=val;VAR2=val2", sets that environment on the
#           arm; with one directory on both sides that is a same-binary A/B of a
#           TU_DEBUG or TU_AUTOTUNE_FLAGS kill switch, which is the cleanest pair
#           available - identical code, only the guarded path differs.
#   TESTS   gpu-ratemeter test names, optionally with .regex subsets, default
#           "pix prim imgbw bufbw latency cs_launch"
#   EXTRA_ARGS  per-test extra flags, "name=arg1+arg2" pairs, e.g.
#           "latency=-spacing=64+-maxsize=64M imgbw=-llc-size=16M+-exec-size=64M"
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

declare -A EXTRA
for spec in ${EXTRA_ARGS:-}; do
    name="${spec%%=*}"; rest="${spec#*=}"
    rest="${rest//+/ }"
    EXTRA["$name"]="$rest"
done

[[ -x "$ratemeter" ]] || { echo "gpu-ratemeter binary not found: $ratemeter" >&2; exit 1; }

names=(); dirs=(); arm_envs=()
for spec in $arms_spec; do
    names+=("${spec%%:*}")
    rest="${spec#*:}"
    d="${rest%%:*}"
    # A third field, "name:dir:VAR=val;VAR2=val2", puts that environment on the arm.  It is
    # what lets one .so be its own baseline when the change it carries has a TU_DEBUG kill
    # switch: the two arms are then the same binary and only the code path differs.
    if [[ "$rest" == *:* ]]; then e="${rest#*:}"; else e=""; fi
    case "$d" in /*) dirs+=("$d") ;; *) dirs+=("$repo/$d") ;; esac
    arm_envs+=("${e//;/ }")
done
for d in "${dirs[@]}"; do
    [[ -f "$d/freedreno_icd.hostout.json" ]] || { echo "no ICD manifest in $d" >&2; exit 1; }
done

if [[ "$pin" == 1 ]]; then
    "$repo/scripts/gpu-clock-pin.sh" on
    trap '"$repo/scripts/gpu-clock-pin.sh" off' EXIT
fi

mkdir -p "$outdir"
# Record the arm order: the report takes the first line as the baseline,
# alphabetical discovery cannot tell base from candidate.
printf '%s\n' "${names[@]}" > "$outdir/arms.txt"
echo "== arms: ${names[*]}"
echo "== tests: $tests, rounds: $rounds, freq: $freq, outdir: $outdir"

for test in $tests; do
    # -freq is accepted by pix, prim and imgbw (gpu-ratemeter option table).
    freq_args=()
    case " $test " in *pix*|*prim*|*imgbw*) freq_args+=("-freq=$freq") ;; esac
    extra_args=()
    read -r -a extra_args <<< "${EXTRA[$test]:-}"
    label="${test//./_}"   # log-file-safe form of the (possibly regex) name
    # Warmup round, discarded: first run compiles the whole shader set.
    for i in "${!names[@]}"; do
        icd="${dirs[$i]}/freedreno_icd.hostout.json"
        read -r -a ae <<< "${arm_envs[$i]}"
        echo "-- warmup $test ${names[$i]}"
        env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES ${ae[@]+"${ae[@]}"} \
            VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
            "$ratemeter" "${freq_args[@]+"${freq_args[@]}"}" ${extra_args[@]+"${extra_args[@]}"} "vk.$test" \
            > "$outdir/$label.warmup-${names[$i]}.log" 2>&1 || \
            echo "   warmup $test ${names[$i]} FAILED (see log)"
    done
    for ((r = 1; r <= rounds; r++)); do
        for ((k = 0; k < ${#names[@]}; k++)); do
            i=$(( (k + r - 1) % ${#names[@]} ))   # rotate order each round
            icd="${dirs[$i]}/freedreno_icd.hostout.json"
            read -r -a ae <<< "${arm_envs[$i]}"
            log="$outdir/$label.r${r}-${names[$i]}.log"
            echo "-- round $r $test ${names[$i]}"
            env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES ${ae[@]+"${ae[@]}"} \
                VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
                "$ratemeter" "${freq_args[@]+"${freq_args[@]}"}" ${extra_args[@]+"${extra_args[@]}"} "vk.$test" > "$log" 2>&1 || \
                echo "   $test r$r ${names[$i]} FAILED (see log)"
        done
    done
done

echo "raw logs: $outdir"