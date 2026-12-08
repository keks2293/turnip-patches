#!/usr/bin/env bash
# Does a draw-free render pass get the same mode with and without the estimator?
#
# 0073 answers a pass with no draws from the render pass's own per-pixel traffic instead of
# running bandwidth_algo::get_optimal_mode.  The claim is not "the new answer is good", it is
# "the answer is identical", because every term of the model that is not a property of the
# render pass is multiplied or guarded by drawcall_count.  The only place that answer is
# visible is the driver's autotune log, so this needs a driver built with the logging compiled
# in (TU_AUTOTUNE_DEBUG_LOG_BASE and _LOG_BANDWIDTH set to 1; the artefact used here is
# out/diag-0073, cand-0073 plus one commit that flips those two lines and nothing else).
#
# One library carries both paths: TU_DEBUG=no_zero_draw_fast restores the estimator.  So the
# comparison below is one .so against itself, which removes every artefact of building twice.
#
#   scripts/zero-draw-rp-mode-check.sh
#
# Env: DIAG_ICD (default ../out/diag-0073), PROBE (default ../build/a740-zero-draw-rp-probe),
# REPEAT (default 3, so a mode that moves between submissions of the same pass shows up).
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
diag="${DIAG_ICD:-$repo/../out/diag-0073/freedreno_icd.hostout.json}"
probe="${PROBE:-$repo/../build/a740-zero-draw-rp-probe}"
repeat="${REPEAT:-3}"
work="${WORK:-/tmp/opencode/zero-draw-mode}"

[[ -f "$diag" && -x "$probe" ]] || { echo "diag ICD or probe missing: $diag $probe" >&2; exit 1; }
mkdir -p "$work"

run_arm() { # name  extra_env...
    local name="$1"; shift
    env -u VK_DRIVER_FILES -u TU_DEBUG -u ZRP_REPEAT VK_DRIVER_FILES="$diag" \
        ZRP_REPEAT="$repeat" "$@" \
        "$probe" > "$work/$name.out" 2> "$work/$name.err"
    # The marker and the decision are printed by different streams, so they are paired by
    # order: one submission of one shape produces exactly one decision on either path.
    awk '/^shape=/ {n++; shape[n] = $1} END {for (i = 1; i <= n; i++) print i, shape[i]}' \
        "$work/$name.out" > "$work/$name.shapes"
    grep -E "no draws: using|selecting" "$work/$name.err" |
        sed -E 's/.*(no draws: using|selecting) ([A-Z]+).*/\2/' > "$work/$name.modes"
    local ns nc
    ns=$(wc -l < "$work/$name.shapes")
    nc=$(wc -l < "$work/$name.modes")
    if [[ "$ns" != "$nc" ]]; then
        echo "$name: $ns shapes but $nc decisions; the pairing below is not valid" >&2
        return 1
    fi
    grep -c "Validation Error" "$work/$name.err" > "$work/$name.vvl" || true
}

run_arm fast
run_arm estimator TU_DEBUG=no_zero_draw_fast

echo "diag=$(basename "$(dirname "$diag")") probe=$(basename "$probe") repeat=$repeat"
echo "fast path = default; estimator = same library with TU_DEBUG=no_zero_draw_fast"
echo

paste "$work/fast.shapes" "$work/fast.modes" "$work/estimator.modes" |
    awk '{ x = ($3 == $4) ? "ok" : "DIFFER"; if (x == "DIFFER") bad++; printf "%-3s %-28s fast=%-7s estimator=%-7s %s\n", $1, $2, $3, $4, x } END { n = bad + 0; printf "\n%d shapes, %d differing\n", NR, n; if (n) exit 1 }'
