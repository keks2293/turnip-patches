#!/bin/bash
# Targeted LRZ-shape scan of a .rd dump: does the game exercise the paths
# 0066/0071 touch?
#
# Signatures (from the 0066/0071 commit messages):
#   FMT6_16_UNORM blits   - the slow whole-image LRZ clear (forfeit path)
#   FMT6_32_UINT blits    - dirty fast-clear markers
#   FD_LRZ_CLEAR          - LRZ clear event/command
#   GRAS_LRZ_VIEW_INFO with BASE_LAYER/LAYER_COUNT 2047, BASE_MIP_LEVEL 15
#                        - the impossible view the OLD (pre-0066) path wrote
#   LRZ_CACHE_FLUSH/INVALIDATE/... - ordinary LRZ event traffic
#
# usage: re4-lrz-scan.sh <dump-dir> <work-dir> [parallel=4]
set -uo pipefail
DUMP=$1; WORK=$2; PAR=${3:-4}
CFF=/tmp/opencode/cffdump-build/src/freedreno/decode/cffdump
export RNN_PATH=${RNN_PATH:-/var/home/armada/opencode/trees/release-27.0.0-p84/src/freedreno/registers}
mkdir -p "$WORK"
find "$DUMP" -name '*.rd' | sort > "$WORK/files.txt"
N=$(wc -l < "$WORK/files.txt"); echo "files: $N"
split -n "l/$PAR" "$WORK/files.txt" "$WORK/chunk_"
for c in "$WORK"/chunk_*; do
    b=$(basename "$c")
    (
        xargs -a "$c" "$CFF" --no-color --no-pager 2>/dev/null | awk -v samp="$WORK/samples-$b.txt" '
            /FMT6_16_UNORM/          { f16++ }
            /FD_LRZ_CLEAR/           { fdlrz++ }
            /GRAS_LRZ_VIEW_INFO/     { lrzview++ }
            /BASE_LAYER = 2047/      { bl2047++ }
            /LAYER_COUNT = 2047/     { lcnt2047++ }
            /BASE_MIP_LEVEL = 15/    { mip15++ }
            /FMT6_32_UINT/           { f32++ }
            /LRZ_CACHE_FLUSH/        { lrzflush++ }
            /LRZ_CACHE_INVALIDATE/   { lrzinv++ }
            /LRZ_Q_CACHE_INVALIDATE/ { lrzqinv++ }
            /LRZ_CLEAR/              { lrzclear++ }
            /LRZ_FLIP_BUFFER/        { lrzflip++ }
            /opcode: CP_BLIT/        { blits++ }
            { if ((/FMT6_16_UNORM/ || /BASE_LAYER = 2047/) && nsamp < 4) { print > samp; nsamp++ } }
            END {
                printf "f16=%d fdlrz=%d lrzview=%d bl2047=%d lcnt2047=%d mip15=%d f32=%d lrzflush=%d lrzinv=%d lrzqinv=%d lrzclear=%d lrzflip=%d blits=%d\n",
                       f16, fdlrz, lrzview, bl2047, lcnt2047, mip15, f32,
                       lrzflush, lrzinv, lrzqinv, lrzclear, lrzflip, blits
            }'
    ) > "$WORK/counts-$b.txt" 2>&1 &
done
wait
echo '=== per-chunk counts ==='
cat "$WORK"/counts-*.txt
echo '=== samples (first matches) ==='
head -16 "$WORK"/samples-* 2>/dev/null || echo '(no samples)'
