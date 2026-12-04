#!/bin/bash
# Whose driver faults when two contexts share the GPU?
#
# dmesg now holds 9 faults with one identical signature - status 00E504E7, ib1 00000001032C6000,
# ib2 00000001032CBC30, offending task a740-rp-bench - eight in one window during an earlier
# pressure experiment and one during a correctness gate run.  Identical IOVAs across processes
# mean one mechanism repeating (msm shares one SMMU domain across contexts, so the same object
# gets the same IOVA), and the question worth answering before any timing or pixel result next to
# them is trusted: does it depend on the driver in the *other* process at all?
#
# Each cell runs a competitor and a probe together, with both drivers pinned explicitly, several
# times, and counts two things: device losses seen in the processes' own output, and new dmesg
# faults in that cell's window.
#
#   scripts/gpu-concurrency-matrix.sh
#   CELLS="A B C D E F"   REPEATS=4
#
# Cell F is the control for "one client on that driver, busy, nothing else": if a driver faults
# there too, the second client is not the cause.
set -uo pipefail

REPO=${REPO:-/var/home/armada/opencode/turnip-patches}
BASE=${BASE:-$REPO/out/mode-replay-k2m/freedreno_icd.hostout.json}
CAND=${CAND:-$REPO/out/tile-end-wmr/freedreno_icd.hostout.json}
STOCK=${STOCK:-/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json}
PROBE=${PROBE:-/var/home/armada/opencode/build/a740-tile-resolve-probe}
HOG=${HOG:-/var/home/armada/opencode/build/a740-rp-bench}
OUT=${OUT:-/tmp/opencode/concurrency-matrix}
REPEATS=${REPEATS:-4}
HOG_CYCLES=${HOG_CYCLES:-12000}
mkdir -p "$OUT"
CELLS=${CELLS:-A B C D E F}

# hog icd | probe icd | extra env for the probe | label
CASES=(
  "BASE|BASE||A both-baseline"
  "BASE|CAND|TU_DEBUG=wmr_tile_end|B baseline-hog wmr-probe"
  "CAND|CAND|TU_DEBUG=wmr_tile_end|C both-wmr"
  "STOCK|BASE||D stock-hog baseline-probe"
  "STOCK|CAND|TU_DEBUG=wmr_tile_end|E stock-hog wmr-probe (the observed fault)"
  "STOCK|||F stock-hog alone, no second client"
)

resolve() { case $1 in BASE) echo "$BASE" ;; CAND) echo "$CAND" ;; STOCK) echo "$STOCK" ;; *) echo "$1" ;; esac; }
faults() { dmesg 2>/dev/null | grep -c 'gpu fault'; }

echo "faults before: $(faults)"
for spec in "${CASES[@]}"; do
   IFS='|' read -r hicd picd penv label <<<"$spec"
   hicd=$(resolve "$hicd")
   lost=0
   f0=$(faults)
   u0=$(cut -d'.' -f1 /proc/uptime)
   for i in $(seq "$REPEATS"); do
      hoglog=$OUT/${label// /_}-$i-hog.log
      probelog=$OUT/${label// /_}-$i-probe.log
      VK_DRIVER_FILES=$hicd TU_AUTOTUNE_ALGO=prefer_gmem RP_SHAPE=0 RP_CYCLES=$HOG_CYCLES \
         "$HOG" >"$hoglog" 2>&1 &
      hp=$!
      if [ -n "$picd" ]; then
         sleep 1
         # shellcheck disable=SC2086
         env VK_DRIVER_FILES=$(resolve "$picd") ITER=600 W=1600 H=900 PASSES=5 SPLIT_CB=1 $penv \
            "$PROBE" >"$probelog" 2>&1
         prc=$?
      else
         prc=skip
      fi
      wait $hp 2>/dev/null
      hrc=$?
      if grep -qE 'FATAL|-> -4' "$hoglog" "$probelog" 2>/dev/null; then
         lost=$((lost + 1))
         echo "   repeat $i: LOST: $(grep -h -m1 -E 'FATAL|-> -4' "$hoglog" "$probelog" 2>/dev/null)"
      fi
   done
   u1=$(cut -d'.' -f1 /proc/uptime)
   printf '%-46s device-lost %d/%d   faults +%d   (%ss)\n' "$label" "$lost" "$REPEATS" \
      "$(( $(faults) - f0 ))" "$((u1 - u0))"
done

echo "faults after: $(faults)"
echo
echo "Reading: only cells with a patched probe would indict the patch; a cell where both processes"
echo "run the unpatched driver says the mechanism is upstream of anything here; cell F says"
echo "whether a second client is needed at all."
