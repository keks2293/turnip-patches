#!/bin/bash
# Check a mode-estimator change over the crossover grid, one .so on both arms.
#
# scripts/rp-mode-map.sh measured which render mode is faster in every cell with the
# two forced modes.  This script measures what a *decision* change does in the same
# cells: both arms run the same build and only the environment differs, so the delta
# is the change and nothing else (same clock wrapper, ABBA order, same probe).
#
# The default pair is the shipped estimator against the shipped estimator plus
# TU_AUTOTUNE_FLAGS=tile_replay; the numbers it should reproduce are in the map: on
# the depth-tested shape 2 the charge should move gpu_ns down to the forced-SYSMEM
# level, on the blended shape 3 it should not move anything, because a cell where
# GMEM is faster must stay GMEM.
#
# Usage:
#   CAND_ICD=out/mode-replay-k2m/freedreno_icd.hostout.json scripts/rp-mode-patch-check.sh
#   ENVBASE=patch-check-k2m ...        # keep several candidate values apart
#   SHAPES="2 3" AREAS="1600x900" DRAWS="8" ROUNDS=3 scripts/rp-mode-patch-check.sh
#
# Cells with 4 draws are skipped by default: below five draw calls the driver returns
# SYSMEM before the estimator runs (tu_autotune.cc ignore_small_rp), so a 4-draw cell
# measures that return rather than the change.  DRAWS="4" implies
# TU_AUTOTUNE_FLAGS=tune_small on both arms.
#
# One GPU workload at a time.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
cand="${CAND_ICD:-$repo/out/mode-replay/freedreno_icd.hostout.json}"
shapes="${SHAPES:-2 3}"
areas="${AREAS:-320x256 640x512 1280x720 1600x900 1920x1080 2560x1440}"
draws="${DRAWS:-8 16 32}"
rounds="${ROUNDS:-3}"
cycles="${RP_CYCLES:-24}"
base_flag="${BASE_FLAG:-}"
cand_flag="${CAND_FLAG:-tile_replay}"
envbase="${ENVBASE:-patch-check}"
# OUTDIR is set per cell below and never inherited: an inherited one would make every
# cell write to the same directory and the runs would overwrite each other silently.
outroot="$repo/results/raw/rp-bench/$envbase"

for shape in $shapes; do
    for area in $areas; do
        for d in $draws; do
            base_f="$base_flag"
            cand_f="$cand_flag"
            cell="s${shape}-${area}-d${d}"
            if [[ "$d" -lt 5 ]]; then
                # Both arms need the flag, only the tested one may differ.
                base_f="tune_small${base_f:+,$base_flag}"
                cand_f="tune_small,$cand_flag"
                cell="${cell}-ts"
            fi
            echo "--- $cell"
            BASE_ICD="$cand" CAND_ICD="$cand" \
                ROUNDS="$rounds" RP_CYCLES="$cycles" \
                ENVNAME="$envbase/$cell" OUTDIR="$outroot/$cell" \
                BASE_ENV="RP_SHAPE=$shape RP_W=${area%x*} RP_H=${area#*x} RP_DRAWS=$d${base_f:+ TU_AUTOTUNE_FLAGS=$base_f}" \
                CAND_ENV="RP_SHAPE=$shape RP_W=${area%x*} RP_H=${area#*x} RP_DRAWS=$d TU_AUTOTUNE_FLAGS=$cand_f" \
                "$repo/scripts/run-rp-bench-ab.sh" 2>&1 | grep -E "^gpu_ns|delta|^\*" || true
        done
    done
done
echo "DONE patch check -> $outroot"
