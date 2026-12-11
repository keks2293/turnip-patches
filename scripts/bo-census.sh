#!/usr/bin/env bash
# How many GEM objects does a workload create per unit of work?  A740.
#
# A reuse cache in front of the GEM allocator can only remove the allocations that actually
# happen, so before one is written the count has to be known.  This host has no strace, no
# perf and no ftrace access, so the count comes from inside the driver: out/diag-bo is the
# ship line plus one diagnostic commit (trees/diag-bo) that counts msm_common_gem_new() and
# msm_common_gem_close() per object kind and dumps the table at process exit.
#
#   scripts/bo-census.sh <workload> [<workload> ...]
#
#   scripts/bo-census.sh --list
#
# Env: DIAG_ICD (default ../out/diag-bo/freedreno_icd.hostout.json), BENCH_DIR
# (default ../build), CORE (default 3), BO_CENSUS_KINDS (default 10: how many kinds per
# workload are printed, and which - a run whose totals do not add up to the kinds shown has
# kinds below the cut, which is what hid `cmd cs` under the rp-bench row once).
#
# Each workload is reported against a unit of work - a frame cycle, or a command-buffer
# lifecycle - so the number reads as "objects per frame".  A total that equals the warmup
# count is the answer "none per frame", which is a real outcome and the one that closes a
# candidate.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
diag="${DIAG_ICD:-$repo/../out/diag-bo/freedreno_icd.hostout.json}"
bins="${BENCH_DIR:-$repo/../build}"
core="${CORE:-3}"

# label | binary | units of work | unit name | env passed to the bench | bench args
#
# The unit counts are derived from each bench, not guessed:
#   a740-rp-bench       RP_CYCLES cycles, each cycle records and submits 5 render passes.
#   a740-cmd-cost-bench one measurement of one kind = CCB_ITERS/CCB_PER_CB command-buffer
#                       lifecycles, recorded twice (K commands, then zero commands), median
#                       of CCB_REPEATS measurements: 2000/20 x 2 x 9 = 1800 lifecycles.
#   a740-candidates-bench the cmdbuf workload re-records 32 small command buffers per
#                       iteration for 200 iterations (both fixed in the source).
CASES=(
  "rp|a740-rp-bench|64|cycle|RP_CYCLES=64|"
  "cmdcost-renderpass|a740-cmd-cost-bench|1800|cb_lifecycle|CCB_ITERS=2000 CCB_PER_CB=20 CCB_KIND=renderpass|"
  "cmdcost-draw|a740-cmd-cost-bench|1800|cb_lifecycle|CCB_ITERS=2000 CCB_PER_CB=20 CCB_KIND=draw|"
  "cmdcost-nothing|a740-cmd-cost-bench|1800|cb_lifecycle|CCB_ITERS=2000 CCB_PER_CB=20 CCB_KIND=nothing|"
  "candidates-cmdbuf|a740-candidates-bench|200|iter||cmdbuf"
)

sels=("$@")
if ((${#sels[@]} == 0)); then
    sels=("${CASES[@]}")
elif [[ "${sels[0]}" == "--list" ]]; then
    for c in "${CASES[@]}"; do
        IFS='|' read -r label _ units unit _ _ <<<"$c"
        printf '%-24s %8s %s\n' "$label" "$units" "$unit"
    done
    exit 0
fi

[[ -f "$diag" ]] || { echo "diag ICD missing: $diag (build trees/diag-bo)" >&2; exit 1; }

work="${WORK:-/tmp/opencode/bo-census}"
mkdir -p "$work"

echo "diag=$(basename "$(dirname "$diag")") bench_dir=$bins pinned_cpu=$core"
echo "counting points: msm_common_gem_new / msm_common_gem_close in tu_knl_drm_msm.cc"
echo

for sel in "${sels[@]}"; do
    spec="$sel"
    [[ "$sel" == *"|"* ]] || {
        # A label was given: pick the matching case.
        found=""
        for c in "${CASES[@]}"; do [[ "${c%%|*}" == "$sel" ]] && found="$c"; done
        [[ -n "$found" ]] || { echo "unknown workload '$sel' (--list)" >&2; continue; }
        spec="$found"
    }
    IFS='|' read -r label bin units unit env args <<<"$spec"

    if [[ ! -x "$bins/$bin" ]]; then
        printf '%-24s NOT BUILT (%s/%s)\n' "$label" "$bins" "$bin"
        continue
    fi

    out="$work/$label.txt"
    # shellcheck disable=SC2086
    taskset -c "$core" env -u VK_DRIVER_FILES VK_DRIVER_FILES="$diag" $env \
        "$bins/$bin" ${args:-} > "$out" 2>&1 || true

    line="$(grep -E '^bo-census: why=(atexit|device_finish)' "$out" | tail -1)"
    if [[ -z "$line" ]]; then
        printf '%-24s no census dump in output (see %s)\n' "$label" "$out"
        continue
    fi
    total_new="$(sed -E 's/.*gem_new=([0-9]+).*/\1/' <<<"$line")"
    total_close="$(sed -E 's/.*gem_close=([0-9]+).*/\1/' <<<"$line")"
    per="$(awk -v n="$total_new" -v u="$units" 'BEGIN {printf "%.4f", (u ? n/u : 0)}')"

    printf '%-24s gem_new=%-8s gem_close=%-8s per_%s=%s  (units=%s)\n' \
        "$label" "$total_new" "$total_close" "$unit" "$per" "$units"

    # The kinds that churn, most first, so a candidate has a name attached to it.
    grep -E '^bo-census:   ' "$out" | head -${BO_CENSUS_KINDS:-10} | sed 's/^bo-census: /      /'
    echo
done

echo "repro: DIAG_ICD=$diag scripts/bo-census.sh rp cmdcost-renderpass candidates-cmdbuf"
