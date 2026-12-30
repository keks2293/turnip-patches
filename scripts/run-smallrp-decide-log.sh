#!/bin/bash
# What the bandwidth estimator answers a small render pass, per draw count.
#
# The timing sweep (scripts/run-smallrp-min-sweep.sh) says deciding is a loss at one
# blended draw and a win at four.  This is the other half of that: the answer the
# estimator gives at each count, so a cutoff can be chosen from the rule rather than
# from a curve of cells.
#
# out/smallrp-min-log is out/smallrp-min with TU_AUTOTUNE_DEBUG_LOG_BANDWIDTH turned on
# and one line printed where the small-render-pass refusal returns.  That makes the
# build slower than the one numbers are taken with; it is here for the decision, not for
# time.  Each run prints every answer it logged, with how many times: an answer that
# changes during a run is the samples counter arriving (0092 bounds it while empty),
# and that is a different statement from "the answer is X".
#
# Not a timing run: the clock is not pinned and the medians of this probe are not read.
set -uo pipefail

repo=/var/home/armada/opencode/turnip-patches
icd=${ICD:-/var/home/armada/opencode/out/smallrp-min-log/freedreno_icd.hostout.json}
bin=${BENCH:-/var/home/armada/opencode/build/a740-rp-bench}
out=${OUT:-/var/home/armada/opencode/results/raw/rp-bench/smallrp-decide-log}
cd "$repo"
mkdir -p "$out"
[[ -f $icd && -x $bin ]] || { echo "missing ICD or bench" >&2; exit 1; }

for shape in ${SHAPES:-3 2}; do
   for area in ${AREAS:-640x360 1280x720 1920x1080}; do
   w=${area%x*}; h=${area#*x}
   for draws in ${DRAWS:-1 2 3 4 6}; do
      for m in 1 5; do
         log=$out/s${shape}-${w}x${h}-d${draws}-M${m}.log
         RP_SHAPE=$shape RP_DRAWS=$draws RP_W=$w RP_H=$h RP_CYCLES=64 \
         TU_SMALL_RP_DECIDE_MIN=$m \
         VK_DRIVER_FILES=$icd VK_ICD_FILENAMES=$icd "$bin" > "$log" 2>&1
         answers=$(grep -o 'selecting [A-Z]*' "$log" | sort | uniq -c | tr '\n' ' ')
         refused=$(grep -c 'draws, refused' "$log")
         fields=$(grep -o 'mean_samples=[0-9]*' "$log" | sort | uniq -c | tr '\n' ' ')
         printf 'shape %s  %sx%s  draws %-2s  M=%s   %srefused=%s\n' "$shape" "$w" "$h" "$draws" "$m" \
            "${answers:-<no estimator line>}" "$refused"
         printf '                  %s\n' "${fields:- }"
      done
   done
done
done
