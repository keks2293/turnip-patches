#!/bin/bash
# Where the host time of a bandwidth decision goes, measured inside the driver.
#
# out/smallrp-cost2 is the candidate's code (candidate 0094) plus
# patches/diag/0043-small-rp-decide-cost-probes.patch and
# patches/diag/0044-small-rp-decide-phase-timer.patch.  TU_DEBUG=probe_decide_timing
# accumulates ns around key generation, the history lookup and the rp_entry attach, and
# prints the averages every 256 calls.  The arm probes of 0043 price the same pieces by
# differencing end_ns, whose floor on this host is several hundred ns; this reads them
# directly on one library.
#
# s3-d1 and s3-d2 are the cells where the estimator answers SYSMEM (results/smallrp-decide-log)
# and the lift costs host time for no change of mode - the cell the trio was dropped for.
# s3-d4 is where it answers GMEM and wins, kept for comparison: there the samples counter
# is armed per tile.
set -uo pipefail

repo=/var/home/armada/opencode/turnip-patches
icd=${ICD:-/var/home/armada/opencode/out/smallrp-cost2/freedreno_icd.hostout.json}
bin=${BENCH:-/var/home/armada/opencode/build/a740-rp-bench}
out=${OUT:-/var/home/armada/opencode/results/raw/rp-bench/smallrp-cost-timing}
extra=${EXTRA_DEBUG:-}
cd "$repo"
mkdir -p "$out"
[[ -f $icd && -x $bin ]] || { echo "missing ICD or bench" >&2; exit 1; }
[[ $- != *v* ]] || true

# No core pin: the device's cores do not share a clock (big 0.4-1.5 GHz, little ~0.6 GHz
# under simple_ondemand) and pinning to core 0 measured 3x slower end_ns than letting the
# scheduler place the run.  The shares between phases are what this prints; read them from
# the run whose total is lowest, and read nothing from the absolute ns.
for cell in ${CELLS:-3:1 3:2 3:4 2:2}; do
   shape=${cell%:*}; draws=${cell#*:}
   log=$out/s${shape}-d${draws}.log
   RP_SHAPE=$shape RP_DRAWS=$draws RP_W=${W:-1280} RP_H=${H:-720} RP_CYCLES=${CYCLES:-1024} \
   TU_DEBUG=${extra:+$extra,}probe_decide_timing \
   VK_DRIVER_FILES=$icd VK_ICD_FILENAMES=$icd "$bin" > "$log" 2>&1
   echo "=== shape $shape, $draws draws, ${CYCLES:-1024} cycles"
   grep -o 'decide-diag:.*' "$log" | tail -2
done
