#!/bin/bash
# Chunked decode+census of a .rd dump directory.
#
# cffdump's RSS grows with the number of files it decodes in one process (the
# 27k-file teardown dump got its decoder OOM-killed above ~3 GB; a 1000-file
# chunk died the same way), so the file list is split into chunks, each chunk
# gets a fresh cffdump process, and per-chunk census JSONs are merged into one
# report.  One failed chunk is logged and skipped, never fatal: the report
# covers whatever decoded, and a re-run with a START offset picks up the rest.
#
# usage: chunked-census.sh <dump-dir> <work-dir> [chunk-size=500] [start-offset=0]
set -uo pipefail
DUMP=$1; WORK=$2; CHUNK=${3:-500}; START=${4:-0}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CFF=${CFFDUMP:-/tmp/opencode/cffdump-build/src/freedreno/decode/cffdump}
export RNN_PATH=${RNN_PATH:-/var/home/armada/opencode/trees/release-27.0.0-p84/src/freedreno/registers}

RUN=$(date +%s)
mkdir -p "$WORK/lists" "$WORK/chunks"
find "$DUMP" -name '*.rd' | sort | tail -n +$((START + 1)) > "$WORK/lists/files-$RUN.txt"
N=$(wc -l < "$WORK/lists/files-$RUN.txt")
echo "run $RUN: $N files (offset $START), chunk size $CHUNK"
split -l "$CHUNK" "$WORK/lists/files-$RUN.txt" "$WORK/lists/c${RUN}_"

for c in "$WORK/lists/c${RUN}_"*; do
    b=$(basename "$c")
    echo "== $b: $(wc -l < "$c") files =="
    xargs -a "$c" "$CFF" --no-color --no-pager 2>/dev/null \
        | python3 "$ROOT/scripts/blit-geometry-census.py" --json > "$WORK/chunks/$b.json.tmp"
    if [ -s "$WORK/chunks/$b.json.tmp" ] \
       && python3 -c "import json,sys; json.load(open(sys.argv[1]))" "$WORK/chunks/$b.json.tmp" 2>/dev/null; then
        mv "$WORK/chunks/$b.json.tmp" "$WORK/chunks/$b.json"
    else
        echo "$b: rc=${PIPESTATUS[0]:-?} FAILED ($(wc -l < "$c") files)" >> "$WORK/failures.log"
        rm -f "$WORK/chunks/$b.json.tmp"
    fi
done

J=$(ls "$WORK/chunks/"*.json 2>/dev/null | wc -l)
F=0; [ -f "$WORK/failures.log" ] && F=$(wc -l < "$WORK/failures.log")
echo "chunks merged: $J, failure log lines: $F"
# quoted glob on purpose: merge-census.py globs the pattern itself; an
# unquoted glob would expand to N args and only argv[1] would be merged
python3 "$ROOT/scripts/merge-census.py" "$WORK/chunks/*.json" > "$WORK/report.txt"
cat "$WORK/report.txt"
