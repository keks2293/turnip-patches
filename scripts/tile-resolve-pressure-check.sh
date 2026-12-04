#!/bin/bash
# Is the GPU really shared, and is a batch really preempted?
#
# Wall time is a weak witness: the correctness probe compares every pixel on the CPU, so it
# stays CPU-bound and its own wall time can even fall while another process owns the GPU.
# The direct measurement is the other process's *per-batch GPU time*: a740-rp-bench reports
# gpu_ns per cycle from GPU timestamps, so if a second context runs inside one of its
# batches, that batch's gpu_ns inflates.  Compare the median gpu_ns of the same run alone and
# with competitors, and the ratio is the evidence that the correctness run under pressure was
# a run with preemption in it.
#
#   ICD=out/mode-replay-k2m/freedreno_icd.hostout.json scripts/tile-resolve-pressure-check.sh
#   HOGS=3                      competitors per measured batch of the hog (default 3)
set -uo pipefail
ICD=${ICD:?set ICD}
PROBE=${PROBE:-/var/home/armada/opencode/build/a740-tile-resolve-probe}
HOG=${HOG:-/var/home/armada/opencode/build/a740-rp-bench}
HOG_CYCLES=${HOG_CYCLES:-4000}
HOGS=${HOGS:-3}
export VK_DRIVER_FILES=$ICD
OUT=/tmp/opencode/pressure-check
mkdir -p "$OUT"

median_gpu() { # median of gpu_ns= over cycle= lines
   grep -o 'gpu_ns=[0-9]*' "$1" | cut -d= -f2 | sort -n |
      awk '{ a[NR] = $1 } END { if (!NR) { print "n/a"; exit } print a[int((NR + 1) / 2)] }'
}

echo "== hog alone, $HOG_CYCLES cycles"
TU_AUTOTUNE_ALGO=prefer_gmem RP_SHAPE=0 RP_CYCLES=$HOG_CYCLES "$HOG" >"$OUT/hog-alone.log" 2>&1
alone=$(median_gpu "$OUT/hog-alone.log")
echo "   median gpu_ns = $alone"

echo "== hog + $HOGS competitors (probe chains and rp-bench, all GPU-busy)"
for i in $(seq "$HOGS"); do
   if [ $((i % 2)) = 1 ]; then
      # GPU-busy, little CPU: a long chain of render passes
      TU_AUTOTUNE_ALGO=prefer_gmem RP_SHAPE=2 RP_CYCLES=100000 \
         "$HOG" >/dev/null 2>&1 &
   else
      # the correctness probe itself, at its largest size: this is the process whose
      # batches we want interrupted
      TU_AUTOTUNE_ALGO=prefer_gmem W=2560 H=1440 PASSES=5 ITER=20000 \
         "$PROBE" >/dev/null 2>&1 &
   fi
done
sleep 2
TU_AUTOTUNE_ALGO=prefer_gmem RP_SHAPE=0 RP_CYCLES=$HOG_CYCLES "$HOG" >"$OUT/hog-contended.log" 2>&1
pkill -f "$(basename "$PROBE")" 2>/dev/null
pkill -f "$(basename "$HOG")" 2>/dev/null
wait 2>/dev/null
contended=$(median_gpu "$OUT/hog-contended.log")
echo "   median gpu_ns = $contended"

python3 - "$alone" "$contended" <<'PY'
import sys
a, c = (float(x) for x in sys.argv[1:3])
print(f"   inflation {c - a:+.0f} ns ({c / a * 100 - 100:+.1f}%)")
print("   a batch that runs alone cannot inflate: seconds of extra time inside one"
      " batch's own gpu_ns window is another context running in it, which is the event"
      " the pixel checks under pressure are watching for."
      if c > a * 1.02 else
      "   no meaningful inflation: the processes are not overlapping inside batches, so a"
      " correctness run 'under pressure' like this would prove nothing")
PY
