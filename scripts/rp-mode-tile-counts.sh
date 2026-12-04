#!/bin/bash
# Record, per crossover cell, the terms the estimator used - including the tile count.
#
# rp-mode-map-decisions.sh records which mode the estimator picks.  This records the
# inputs next to it, from the same diagnostic build (compile-time autotune logging):
# the last bandwidth print of a run carries mean_samples, the per-pixel terms, both
# totals and, since the tile-replay work, vsc_tile_count and tile_replay_bandwidth.
#
# The tile count matters because it is not what the bin size in an rd dump suggests.
# The driver chooses a tile size per framebuffer, so a small framebuffer is rendered in
# one tile even where ceil(area / 384x928) says more: measured on the a740, 640x512 with
# colour+depth gets vsc_tile_count=1, and 1920x1080 colour-only gets 3, not 6.  Any
# per-tile cost has to be fitted against the driver's number, not against a bin size
# read off one dump (scripts/rp-mode-map-fit.py does that fit).
#
# Usage:
#   DIAG_ICD=out/mode-replay-diag/freedreno_icd.hostout.json scripts/rp-mode-tile-counts.sh
#   SHAPES="0 1" scripts/rp-mode-tile-counts.sh        # the five-pass chains too
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
diag="${DIAG_ICD:-$repo/out/mode-replay-diag/freedreno_icd.hostout.json}"
bin="${RP_BIN:-/var/home/armada/opencode/build/a740-rp-bench}"
shapes="${SHAPES:-2 3}"
areas="${AREAS:-320x256 640x512 1280x720 1600x900 1920x1080 2560x1440}"
draws="${DRAWS:-4 8 16 32}"
cycles="${RP_CYCLES:-8}"
flags="${FLAGS:-tile_replay}"
outdir="${OUTDIR:-$repo/results/raw/rp-bench/tile-counts}"

[[ -f "$diag" ]] || { echo "diagnostic ICD missing: $diag" >&2; exit 1; }
mkdir -p "$outdir"

for shape in $shapes; do
    if [[ "$shape" == "0" || "$shape" == "1" ]]; then
        # The chains run at the probe's own default size; their passes are the point,
        # not the area, and the hashes in the log name them apart.
        cell="s${shape}-chain"
        env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
            VK_DRIVER_FILES="$diag" VK_ICD_FILENAMES="$diag" \
            TU_AUTOTUNE_FLAGS="$flags" RP_SHAPE="$shape" RP_CYCLES="$cycles" \
            "$bin" > "$outdir/$cell.out" 2> "$outdir/$cell.txt"
        echo "$cell $(grep -c 'autotune-bw' "$outdir/$cell.txt") prints"
        continue
    fi
    for area in $areas; do
        for d in $draws; do
            f="$flags"
            cell="s${shape}-${area}-d${d}"
            if [[ "$d" -lt 5 ]]; then
                f="tune_small,$flags"
                cell="${cell}-ts"
            fi
            env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
                VK_DRIVER_FILES="$diag" VK_ICD_FILENAMES="$diag" \
                TU_AUTOTUNE_FLAGS="$f" RP_SHAPE="$shape" \
                RP_W="${area%x*}" RP_H="${area#*x}" RP_DRAWS="$d" RP_CYCLES="$cycles" \
                "$bin" > "$outdir/$cell.out" 2> "$outdir/$cell.txt"
            echo "$cell $(grep -c 'autotune-bw' "$outdir/$cell.txt") prints"
        done
    done
done
echo "DONE tile counts -> $outdir"
