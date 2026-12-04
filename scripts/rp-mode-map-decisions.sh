#!/bin/bash
# Record what the shipped bandwidth estimator decides for each cell of the map.
#
# rp-mode-map.sh measures which mode is faster; this records what the driver
# actually chooses there, by running each cell once under the diagnostic ICD
# (out/autotune-log), whose at_log_bandwidth_h lines print the mode and every term
# of the model.  Without this the map only says the model is wrong somewhere; with
# it the map says "the model chose GMEM here and that costs 42%".
#
# Usage: scripts/rp-mode-map-decisions.sh            (shape 2 grid)
#   RP_SHAPE=3 scripts/rp-mode-map-decisions.sh    (the blended control)
#   DIAG_ICD, AREAS, DRAWS, RP_SHAPE, RP_CYCLES as in rp-mode-map.sh.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
diag="${DIAG_ICD:-$repo/out/autotune-log/freedreno_icd.hostout.json}"
outdir="${OUTDIR:-$repo/results/raw/rp-bench/map-decisions}"
areas="${AREAS:-320x256 640x512 1280x720 1600x900 1920x1080 2560x1440}"
draws_list="${DRAWS:-4 8 16 32}"
shape="${RP_SHAPE:-2}"
# SUFFIX / EXTRA_ENV as in rp-mode-map.sh: a low-draw cell needs
# EXTRA_ENV='TU_AUTOTUNE_FLAGS=tune_small' for the estimator to decide at all.
suffix="${SUFFIX:-}"
extra_env="${EXTRA_ENV:-}"
cycles="${RP_CYCLES:-4}"
bin="${RP_BIN:-/var/home/armada/opencode/build/a740-rp-bench}"

[[ -f "$diag" ]] || { echo "diagnostic ICD missing: $diag" >&2; exit 1; }
mkdir -p "$outdir"

for area in $areas; do
    for d in $draws_list; do
        cell="s${shape}-${area}-d${d}${suffix}"
        env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
            VK_DRIVER_FILES="$diag" VK_ICD_FILENAMES="$diag" \
            $extra_env \
            RP_SHAPE="$shape" RP_W="${area%x*}" RP_H="${area#*x}" RP_DRAWS="$d" \
            RP_CYCLES="$cycles" "$bin" > "$outdir/$cell.txt" 2>&1 || true
        printf "%-16s %s\n" "$cell" \
            "$(grep -oE 'selecting [A-Z]+' "$outdir/$cell.txt" | sort | uniq -c | tr '\n' ' ')"
    done
done
echo "DONE decisions -> $outdir"
