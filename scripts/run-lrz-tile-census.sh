#!/bin/bash
# RD packet census for audit item L-1 (docs/a740-code-audit-2026-12-01.md, s. 8):
# the LRZ buffer flip used to be emitted before every gmem tile and guarded by the
# CP-side TU_PREDICATE_FIRST_TILE, although only the first tile can use it.
#
# The probe draws with LRZ active; the census compares the command streams of two
# drivers and counts exactly the packets the change removes.  Expected delta for a
# gmem renderpass with an LRZ image, N emitted tiles and !reuse_previous_state:
#
#   CP_COND_REG_EXEC  -(2N - 1)   3 dwords each
#   CP_REG_TEST       -(N + 1)    4 dwords each
#   CP_EVENT_WRITE7   -(N - 1)    2 dwords each
#   total             -(12N - 1) dwords
#
# With reuse_previous_state (depth LOAD_OP_LOAD) no flip was ever emitted, so the
# only change there is the predicate clear: CP_REG_TEST -(N + 1), -(4N + 4) dwords.
# The surviving flip has to stay where it was, so `event LRZ_FLIP_BUFFER` must be
# counted the same number of times in both drivers - it is one flip per tile loop,
# and a renderpass resumed after suspension re-arms it, so a resumed renderpass
# shows two in both drivers.
#
# Usage:
#   BASE_ICD=/path/icd.json CAND_ICD=/path/icd.json scripts/run-lrz-tile-census.sh
#
# Packet evidence only, never FPS (docs/a740-packet-count-evidence.md).  One GPU
# workload at a time: CTS and other probes must not run alongside this.
set -uo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
PROBE="${PROBE:-/tmp/opencode/testout/a740-lrz-tile-probe}"
CFFDUMP="${CFFDUMP:-/tmp/opencode/mesa27-a740-opt/build-a740/src/freedreno/decode/cffdump}"
RNN_PATH="${RNN_PATH:-/tmp/opencode/mesa27-a740-opt/src/freedreno/registers}"
DUMPROOT="${DUMPROOT:-/tmp/opencode/rd-lrz-tile}"
OUTDIR="${OUTDIR:-$REPO/results/raw/lrz-tile-census}"

export RNN_PATH

[ -x "$PROBE" ]   || { echo "no probe at $PROBE - build it: scripts/build-test.sh" >&2; exit 1; }
[ -x "$CFFDUMP" ] || { echo "no cffdump at $CFFDUMP - build it in the Mesa worktree with -Dtools=freedreno" >&2; exit 1; }

mkdir -p "$OUTDIR"

run_one() {
   local label="$1" icd="$2"
   local dumpdir="$DUMPROOT-$label"
   rm -rf "$dumpdir"
   # The driver gzopens into FD_RD_DUMP_PATH without creating it; a missing
   # directory makes every dump fail with ENOENT and the census reads zeros.
   mkdir -p "$dumpdir"

   echo "== $label: $icd"
   env -u VK_ICD_FILENAMES \
      VK_DRIVER_FILES="$icd" \
      FD_RD_DUMP=enable \
      FD_RD_DUMP_PATH="$dumpdir" \
      FD_RD_DUMP_TESTNAME="lrz-tile-$label" \
      "$PROBE" > "$OUTDIR/probe-$label.log" 2>&1
   local rc=$?
   echo "   probe exit: $rc"
   tail -14 "$OUTDIR/probe-$label.log" | sed 's/^/   | /'

   local txt=0
   for rd in "$dumpdir"/*.rd; do
      [ -e "$rd" ] || continue
      "$CFFDUMP" --no-color --no-pager "$rd" > "${rd%.rd}.txt" 2>&1
      txt=$((txt + 1))
   done
   echo "   decoded $txt .rd streams"

   # One line per counter: name, packets, dwords.  cffdump prints each packet as
   # "opcode: NAME (id) (N dwords)" and each recognised event as "event NAME".
   cat "$dumpdir"/*.txt | awk '
      $1 == "opcode:" { pk[$2]++; n = $4; gsub(/[^0-9]/, "", n); dw[$2] += n }
      $1 == "event"   { ev[$2]++ }
      END {
         print "CP_COND_REG_EXEC", pk["CP_COND_REG_EXEC"] + 0, dw["CP_COND_REG_EXEC"] + 0
         print "CP_REG_TEST", pk["CP_REG_TEST"] + 0, dw["CP_REG_TEST"] + 0
         print "CP_EVENT_WRITE7", pk["CP_EVENT_WRITE7"] + 0, dw["CP_EVENT_WRITE7"] + 0
         print "event_LRZ_FLIP_BUFFER", ev["LRZ_FLIP_BUFFER"] + 0, 0
      }' > "$OUTDIR/counts-$label.txt"
   sed 's/^/   /' "$OUTDIR/counts-$label.txt"
}

run_one base "${BASE_ICD:?BASE_ICD=/path/to/icd.json}"
run_one cand "${CAND_ICD:?CAND_ICD=/path/to/icd.json}"

echo "== delta (cand - base)"
awk '
   NR == FNR { pk[$1] = $2; dw[$1] = $3; next }
   { printf "   %-22s packets %+6d  dwords %+8d\n", $1, $2 - pk[$1], $3 - dw[$1] }
' "$OUTDIR/counts-base.txt" "$OUTDIR/counts-cand.txt"

echo "raw probe logs and decoded streams: $OUTDIR"
echo "rd streams: $DUMPROOT-base $DUMPROOT-cand"
