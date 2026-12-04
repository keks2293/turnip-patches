#!/bin/bash
# Correctness gate for the per-tile resolve wait (backlog 0055): one deterministic
# store->load chain, run against two drivers at the same sizes and iteration counts.
#
# The gate is only meaningful if the BASE arm passes first, so the script says so explicitly
# when it does not - a probe that fails on the unpatched driver validates nothing, which is
# what stranded candidate 0052.
#
#   BASE_ICD=out/mode-replay-k2m/freedreno_icd.hostout.json \
#   CAND_ICD=out/tile-end-nowait/freedreno_icd.hostout.json \
#   CAND_ENV='TU_DEBUG=nowait_tile_end' scripts/tile-resolve-gate.sh
#
# Every case runs in both forced modes: the per-tile waits exist only in GMEM, so a candidate
# must be inert in SYSMEM.
#
# With PRESSURE=1 every case is repeated while a second process keeps the GPU busy - and the
# script then says whether that actually reached inside a batch.  Wall time is not evidence
# (a probe that compares every pixel on the CPU stays CPU-bound while another process owns the
# GPU), so the measurement is the competitor's own per-batch gpu_ns, taken from GPU timestamps
# inside its own batches: if a second context ran inside those batches the number inflates.
# Below OVERLAP_MIN the case is reported as not-a-preemption-test, because calling it one when
# nothing overlapped is exactly the mistake this mode was first written with.  Nothing here
# kills a client with GPU work in flight: that produced GPU faults and hangcheck recoveries
# (results/rp-tile-end-wait-arms.log section 3), and a recovered GPU is not a test subject.
set -uo pipefail

BASE_ICD=${BASE_ICD:?set BASE_ICD to the unpatched driver}
CAND_ICD=${CAND_ICD:?set CAND_ICD to the driver under test}
CAND_ENV=${CAND_ENV:-}
PROBE=${PROBE:-/var/home/armada/opencode/build/a740-tile-resolve-probe}
HOG=${HOG:-/var/home/armada/opencode/build/a740-rp-bench}
OUTDIR=${OUTDIR:-/tmp/opencode/tile-resolve}
ITER=${ITER:-2000}
PRESSURE=${PRESSURE:-0}
HOG_CYCLES=${HOG_CYCLES:-12000}
mkdir -p "$OUTDIR"

# name | environment given to the probe
CASES=(
  "gmem|TU_AUTOTUNE_ALGO=prefer_gmem W=1600 H=900 PASSES=5"
  "gmem-split|TU_AUTOTUNE_ALGO=prefer_gmem W=1600 H=900 PASSES=5 SPLIT_CB=1"
  "gmem-big|TU_AUTOTUNE_ALGO=prefer_gmem W=2560 H=1440 PASSES=5"
  "gmem-small|TU_AUTOTUNE_ALGO=prefer_gmem W=640 H=512 PASSES=5"
  "gmem-passes8|TU_AUTOTUNE_ALGO=prefer_gmem W=1600 H=900 PASSES=8"
  "sysmem|TU_AUTOTUNE_ALGO=prefer_sysmem W=1600 H=900 PASSES=5"
)

PLIST=(plain)
[ "$PRESSURE" = 1 ] && PLIST+=(press)

# Median gpu_ns over the competitor's own cycle lines.
median_gpu() {
   grep -o 'gpu_ns=[0-9]*' "$1" | cut -d= -f2 | sort -n |
      awk '{ a[NR] = $1 } END { if (!NR) { print 0; exit } print a[int((NR + 1) / 2)] }'
}

HOG_SOLO=
if [ "$PRESSURE" = 1 ]; then
   # What one batch of the competitor costs with the GPU to itself; every pressure case is
   # judged against this.
   TU_AUTOTUNE_ALGO=prefer_gmem RP_SHAPE=0 RP_CYCLES=3000 "$HOG" >"$OUTDIR/hog-solo.log" 2>&1
   HOG_SOLO=$(median_gpu "$OUTDIR/hog-solo.log")
   echo "competitor gpu_ns alone: $HOG_SOLO (3000 cycles); overlap needs >= ${OVERLAP_MIN:-5}% above this"
   [ "$HOG_SOLO" = 0 ] && { echo "competitor produced no cycles: pressure mode is off"; PRESSURE=0; PLIST=(plain); }
   echo
fi

overall=0
overlap_seen=0
lost=0
for spec in "${CASES[@]}"; do
   name=${spec%%|*}
   envline=${spec#*|}
   for arm in base cand; do
      icd=$BASE_ICD
      cenv=$envline
      if [ "$arm" = cand ]; then
         icd=$CAND_ICD
         cenv="$envline $CAND_ENV"
      fi
      for p in "${PLIST[@]}"; do
         out=$OUTDIR/$arm-$name.log
         tag=$arm-$name
         iters=$ITER
         hog=
         hoglog=$OUTDIR/$arm-$name-hog.log
         note=
         if [ "$p" = press ]; then
            out=$OUTDIR/$arm-$name-pressure.log
            tag=$arm-$name/press
            iters=$((ITER / 4))
            # The competitor's driver is a variable, not an accident.  Left alone it inherits
            # whatever VK_DRIVER_FILES the caller's shell holds, and then a fault in the
            # competitor gets attributed to whichever driver the case happens to be testing.
            #
            # Bounded, and waited for rather than signalled: a client killed with GPU work in
            # flight produces faults and hangcheck recoveries, so the run has to end by itself.
            VK_DRIVER_FILES=${HOG_ICD:-$icd} TU_AUTOTUNE_ALGO=prefer_gmem RP_SHAPE=0 \
               RP_CYCLES=$HOG_CYCLES "$HOG" >"$hoglog" 2>&1 &
            hog=$!
            sleep 1
         fi
         # shellcheck disable=SC2086
         VK_DRIVER_FILES=$icd ITER=$iters env $cenv "$PROBE" >"$out" 2>&1
         rc=$?
         if [ -n "$hog" ]; then
            wait "$hog" 2>/dev/null
            hog_med=$(median_gpu "$hoglog")
            # A competitor that loses the device is evidence of a different kind, and it must
            # not hide inside a nonsense inflation number: the first run of this mode reported
            # -100% overlap where the competitor had in fact died with VK_ERROR_DEVICE_LOST.
            if grep -qE 'FATAL|VK_ERROR_DEVICE_LOST|-> -4' "$hoglog"; then
               lost=$((lost + 1))
               note="competitor LOST THE DEVICE: $(grep -m1 -E 'FATAL|-> -4' "$hoglog")"
               printf '%-26s exit=%-3s %s\n' "$tag" "$rc" "$(grep -E '^(PASS|FAIL)' "$out" | head -1)"
               printf '%-26s          %s\n' '' "$note"
               overall=1
               continue
            fi
            # A number, not a formatted string: the comparison and the label come from the same
            # value, so the verdict and the text printed with it cannot disagree.
            infl=$(python3 -c "a,h=float($HOG_SOLO),float($hog_med); print((h / a - 1) * 100 if a else 0)")
            if python3 -c "import sys; sys.exit(0 if $infl >= float('${OVERLAP_MIN:-5}') else 1)"; then
               note="$(printf 'overlap %+.1f%% (a real second context ran inside its batches)' "$infl")"
               overlap_seen=1
            else
               note="$(printf 'overlap %+.1f%% -> NOT a preemption test' "$infl")"
            fi
         fi
         printf '%-26s exit=%-3s %s\n' "$tag" "$rc" "$(grep -E '^(PASS|FAIL)' "$out" | head -1)"
         [ -n "$note" ] && printf '%-26s          %s\n' '' "$note"
         if [ "$arm" = base ] && [ $rc != 0 ]; then
            echo "  ^ baseline fails this case, so the case cannot say anything about the candidate"
         fi
         [ $rc != 0 ] && overall=1
      done
   done
done

if [ "$PRESSURE" = 1 ] && [ "$overlap_seen" = 0 ]; then
   echo
   echo "No pressure case reached ${OVERLAP_MIN:-5}% gpu_ns inflation, so on this host no case"
   echo "had another context inside its batches.  These runs say nothing about preemption, which"
   echo "is the hazard the per-tile wait is documented against (CP_SET_MARKER_0.USES_GMEM, 'used"
   echo "by preemption to determine if GMEM needs to be saved or not')."
fi

if [ "$lost" != 0 ]; then
   echo
   echo "$lost pressure case(s): the competitor lost the device while the probe kept rendering."
   echo "Check dmesg for 'gpu fault' + 'hangcheck recover' in the window, and which driver each"
   echo "process used (HOG_ICD, and VK_DRIVER_FILES per arm): a fault with the same status and"
   echo "the same ib1/ib2 IOVA in every occurrence is one mechanism repeating, not n accidents."
fi

echo "overall: $([ $overall = 0 ] && echo 'both arms clean' || echo 'at least one arm failed')"
exit $overall
