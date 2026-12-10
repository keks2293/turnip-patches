#!/usr/bin/env bash
# Does a render pass that cannot feed the samples counter get the same mode with and without a history?
#
# 0086 answers such a pass with bandwidth_algo::model() directly, skipping the history lookup, the
# history node and the entry the pass would carry.  The claim is not "the new answer is good", it is
# "the answer is identical": with the read-modify-write credit on, the draw traffic the counter feeds
# sits on both sides of the comparison at the same weight, and the credit itself is a product of
# drawcall_rmw_bandwidth_per_sample_sum, which a pass with no blended and no logic-op-read draw never
# fills.  The only place the answer is visible is the driver's autotune log, so this needs a driver
# built with the logging compiled in (TU_AUTOTUNE_DEBUG_LOG_BASE and _LOG_BANDWIDTH set to 1; the
# artefact used here is out/diag-0086, cand-0086 plus one commit that flips those two lines).
#
# One library carries both paths: TU_DEBUG=no_unsampled_fast restores the history path.  So the
# comparison below is one .so against itself, which removes every artefact of building twice.
#
#   scripts/rp-unsampled-mode-check.sh
#
# Env: DIAG_ICD (default ../out/diag-0086), BIN (default ../build/a740-rp-bench),
#      SHAPES (default "0 1 2 3 4 5"), CYCLES (default 3), RP_W (default 640), RP_H (default 360),
#      RP_DRAWS (default 8), WORK (default /tmp/opencode/unsampled-mode)
#
# Shape 3 blends, and half of shape 5's cells do: there the fast path must stay out, and that is
# the control that it does not skip a pass that measures.  Shapes 0, 1, 2 and 4 never read the
# attachment they write, so they are the passes the fast path takes.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
diag="${DIAG_ICD:-$repo/../out/diag-0086/freedreno_icd.hostout.json}"
bin="${BIN:-$repo/../build/a740-rp-bench}"
shapes="${SHAPES:-0 1 2 3 4 5}"
cycles="${CYCLES:-3}"
rp_w="${RP_W:-640}"
rp_h="${RP_H:-360}"
rp_draws="${RP_DRAWS:-8}"
work="${WORK:-/tmp/opencode/unsampled-mode}"

[[ -f "$diag" && -x "$bin" ]] || { echo "diag ICD or bench missing: $diag $bin" >&2; exit 1; }
mkdir -p "$work"

run_arm() { # shape  name  extra_env...
    local shape="$1" name="$2"; shift 2
    env -u VK_DRIVER_FILES -u TU_DEBUG VK_DRIVER_FILES="$diag" \
        RP_SHAPE="$shape" RP_CYCLES="$cycles" RP_W="$rp_w" RP_H="$rp_h" RP_DRAWS="$rp_draws" \
        "$@" "$bin" > "$work/$shape-$name.out" 2> "$work/$shape-$name.err"
    # One line per tuned render pass, on either path: the estimator's own log.  Both arms reach it
    # through bandwidth_algo::model() - the fast path calls that same function with mean_samples
    # at 0 - so it is the only marker the two arms print alike.  The fast path's own line is a
    # second print for the same pass and is counted separately, never compared across arms.
    # `hash mode`, so the identity sequence is compared too: a fast path that skipped the key
    # salt would move the hashes of every later instance and show up here.
    grep -hE "autotune-bw [0-9a-f]+: [0-9]+ selecting [A-Z]+" "$work/$shape-$name.err" |
        sed -E 's/.*autotune-bw ([0-9a-f]+): [0-9]+ selecting ([A-Z]+).*/\1 \2/' > "$work/$shape-$name.modes"
    grep -c "Validation Error" "$work/$shape-$name.err" > "$work/$shape-$name.vvl" || true
}

echo "diag=$(basename "$(dirname "$diag")") bench=$(basename "$bin") cycles=$cycles ${rp_w}x${rp_h} draws=$rp_draws"
echo "fast path = default; history = same library with TU_DEBUG=no_unsampled_fast"
echo

bad=0
for shape in $shapes; do
    run_arm "$shape" fast
    run_arm "$shape" history TU_DEBUG=no_unsampled_fast

    nf=$(grep -c "no destination read: using" "$work/$shape-fast.err" || true)
    nh=$(grep -c "no destination read: using" "$work/$shape-history.err" || true)
    nl_f=$(wc -l < "$work/$shape-fast.modes")
    nl_h=$(wc -l < "$work/$shape-history.modes")

    if [[ "$nl_f" != "$nl_h" ]]; then
        echo "shape $shape: $nl_f decisions on the fast path, $nl_h on the history path; not comparable"
        bad=$((bad + 1))
        continue
    fi
    if [[ "$nh" -gt 0 ]]; then
        echo "shape $shape: TU_DEBUG=no_unsampled_fast still takes the fast path ($nh lines)"
        bad=$((bad + 1))
    fi
    if diff -q "$work/$shape-fast.modes" "$work/$shape-history.modes" > /dev/null; then
        verdict="identical"
    else
        verdict="DIFFERS"
        bad=$((bad + 1))
        diff "$work/$shape-history.modes" "$work/$shape-fast.modes" | head -10
    fi
    printf 'shape %s: %-9s %s decisions, fast path %s of them, estimator lines %s/%s, vvl %s/%s\n' \
        "$shape" "$verdict" "$nl_f" "$nf" "$nl_f" "$nl_h" \
        "$(cat "$work/$shape-fast.vvl")" "$(cat "$work/$shape-history.vvl")"
done

echo
if [[ "$bad" -gt 0 ]]; then
    echo "$bad of $(echo $shapes | wc -w) shapes differ; the fast path is not decision-neutral"
    exit 1
fi
echo "every shape answers the same, mode for mode, with and without the history"
