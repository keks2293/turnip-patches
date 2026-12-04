#!/bin/bash
# GMEM/SYSMEM crossover map for one driver build.
#
# Why this exists: the bandwidth estimator in tu_autotune.cc picks the render mode
# from a pixel-bandwidth model, and on the a740-rp-bench vehicle that model picks
# GMEM in regimes where GMEM measures 30-51% slower than SYSMEM
# (docs/a740-code-audit-2026-12-01.md sec 12.12).  To change the model with any
# confidence, the price of the two modes has to be known as a function of the two
# variables the model actually sees - render area and draw count - instead of at
# one shape.  The rd dumps show why area matters: with a 384x928 bin, a 1600x900
# renderpass is 5 tiles and cffdump counts 48 CP_DRAW_INDX_OFFSET in the GMEM
# stream against 8 in the SYSMEM stream, i.e. every draw is re-executed once per
# tile.  Nothing in the estimator has a term for that.
#
# The map is measured with the two pure modes (TU_AUTOTUNE_ALGO=prefer_gmem /
# prefer_sysmem), because a decision function can only be validated against
# forced outcomes; the estimator's own choice is recorded separately, by running
# the same cells once under the diagnostic ICD (see rp-mode-map-report.py).
#
# The cell name carries the shape, because shapes 2 and 3 are the two sides of the
# question: shape 2 (forward pass, depth test) measures SYSMEM 30-43% faster, shape
# 3 (blended pass, attachment loaded) measures GMEM 24% faster.  A model that gets
# both wrong is not badly calibrated, it has no information - see rp-mode-map-report.py.
#
# Usage:
#   scripts/rp-mode-map.sh                       # default grid, shape 2
#   RP_SHAPE=3 scripts/rp-mode-map.sh            # the blended control
#   AREAS='320x256 1600x900' DRAWS='4 16' scripts/rp-mode-map.sh
#   ROUNDS=2 RP_CYCLES=24 scripts/rp-mode-map.sh
#
# Every cell is one ABBA pair through scripts/run-rp-bench-ab.sh with
# BASE_ENV/CAND_ENV, so the arms alternate and drift is cancelled the same way as
# in a two-build comparison, and every run is wrapped by gpu-clock-wrap.py.  Raw
# logs land in results/raw/rp-bench/map/<area>-d<draws>/ and the table comes from
# scripts/rp-mode-map-report.py.
#
# One GPU workload at a time.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
mapdir="${MAPDIR:-$repo/results/raw/rp-bench/map}"
areas="${AREAS:-320x256 640x512 1280x720 1600x900 1920x1080 2560x1440}"
draws_list="${DRAWS:-4 8 16 32}"
rounds="${ROUNDS:-3}"
cycles="${RP_CYCLES:-24}"
shape="${RP_SHAPE:-2}"
# EXTRA_ENV goes to both arms and SUFFIX keeps the cell from overwriting the grid
# it modifies.  The case it exists for: with fewer than five draws the driver
# returns SYSMEM for both modes before the prefer_* early return
# (tu_autotune.cc ignore_small_rp, see the audit), so a low-draw cell is only a
# mode comparison with TU_AUTOTUNE_FLAGS=tune_small, e.g.
#   DRAWS=4 SUFFIX=-ts EXTRA_ENV='TU_AUTOTUNE_FLAGS=tune_small' scripts/rp-mode-map.sh
suffix="${SUFFIX:-}"
extra_env="${EXTRA_ENV:-}"
icd="${ICD:-$repo/out/sparse-tiled-guard/freedreno_icd.hostout.json}"

mkdir -p "$mapdir"

for area in $areas; do
    w="${area%x*}"
    h="${area#*x}"
    for d in $draws_list; do
        cell="s${shape}-${area}-d${d}${suffix}"
        echo "### $cell"
        ENVNAME="map/$cell" \
        BASE_ICD="$icd" CAND_ICD="$icd" \
        ROUNDS="$rounds" \
        BASE_ENV="$extra_env RP_SHAPE=$shape RP_W=$w RP_H=$h RP_DRAWS=$d RP_CYCLES=$cycles TU_AUTOTUNE_ALGO=prefer_gmem" \
        CAND_ENV="$extra_env RP_SHAPE=$shape RP_W=$w RP_H=$h RP_DRAWS=$d RP_CYCLES=$cycles TU_AUTOTUNE_ALGO=prefer_sysmem" \
            "$repo/scripts/run-rp-bench-ab.sh" > "$mapdir/$cell.out" 2>&1 || {
            echo "   FAILED $cell" >&2
            continue
        }
        grep -h "^gpu_ns" "$mapdir/$cell"/*.log 2>/dev/null | head -2 || true
    done
done
echo "DONE map -> $mapdir"
