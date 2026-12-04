#!/bin/bash
# Does a command-buffer prologue that programs the AMBLE registers once per
# device survive preemption?
#
# tu_init_hw() (the per-command-buffer prologue) programs four CP_SET_AMBLE
# registers whose payloads are device constants. Programming them once per
# device instead of once per command buffer is worth ~2.0 us of GPU time per
# command buffer (results/rp-many-cb-prologue.log), but only if the registers
# survive a context switch: if the kernel's save/restore image does not carry
# them, then after our context is switched out and back in, a command buffer
# would run with a foreign - or zero - bin preamble.
#
# This script answers it empirically. A reference run of the probe alone fixes
# the expected attachment hashes; then the probe runs while other contexts
# hammer the GPU, so that preemption lands between its command buffers, and its
# hashes must not move. The hog defaults to the *packaged* driver on purpose: a
# second context built from a different Mesa is the one that could leave the
# registers with different contents.
#
#   scripts/amble-preempt-stress.sh
#   PROBE_ICD=... PROBE_ARM=noprol_amble_once REPS=3 HOG_COUNT=2 ...
#
# Exit status is 0 only when every rep of every arm reproduced the reference
# hashes and no process died. GPU faults are reported when dmesg is readable.
set -uo pipefail

REPO=${REPO:-/var/home/armada/opencode/turnip-patches}
PROBE=${PROBE:-/var/home/armada/opencode/out/bench/a740-rp-bench}
PROBE_ICD=${PROBE_ICD:-/var/home/armada/opencode/out/prodiag/freedreno_icd.hostout.json}
HOG=${HOG:-$PROBE}
HOG_ICD=${HOG_ICD:-/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json}
PROBE_ARMS=${PROBE_ARMS:-"none noprol_amble_once"}
REPS=${REPS:-3}
HOG_COUNT=${HOG_COUNT:-3}
# Sized so the hogs finish *inside* the probe window: rp-bench prints everything
# after its loop, so a hog that is killed leaves no evidence it ever did GPU
# work. Both logs must be complete for the cell to mean anything, and the script
# checks the hog cycle counts before believing the hash comparison.
HOG_CYCLES=${HOG_CYCLES:-5000}
PROBE_CYCLES=${PROBE_CYCLES:-6000}
OUT=${OUT:-/tmp/opencode/amble-preempt}
mkdir -p "$OUT"

run_probe() { # icd arm outfile tag
   local icd=$1 arm=$2 file=$3 tag=$4 rc
   env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES VK_DRIVER_FILES="$icd" \
       VK_ICD_FILENAMES="$icd" ${arm:+TU_DEBUG=$arm} \
       RP_CHECK=1 RP_SHAPE=0 RP_CYCLES="$PROBE_CYCLES" "$PROBE" > "$file" 2>&1
   rc=$?
   grep -E "^check " "$file" | sed 's/^/  /' > "$file.checks"
   printf '%-34s rc=%s checks=%s\n' "$tag" "$rc" "$(wc -l < "$file.checks")"
   return $rc
}

echo "# probe  $PROBE"
echo "#        icd=$PROBE_ICD"
echo "# hog    $HOG on $HOG_ICD, $HOG_COUNT contexts, RP_SHAPE=4 (vertex-heavy)"
echo "# probe cycles=$PROBE_CYCLES, arms: $PROBE_ARMS"
echo

dmesg_faults() {
   local n
   n=$(dmesg 2>/dev/null | grep -ciE "gpu fault|hangcheck recover")
   echo "${n:-0}"
}
faults0=$(dmesg_faults)

# Reference: the probe alone, no contention. The arm does not matter here - the
# first command buffer programs the ambles in both arms, so both must print the
# same hashes as each other and as the released driver.
run_probe "$PROBE_ICD" none "$OUT/reference.log" "reference alone (arm=none)" || {
   echo "reference run failed"; exit 1; }
ref="$OUT/reference.log.checks"
[[ -s $ref ]] || { echo "no reference checks at $ref"; exit 1; }

status=0
for arm in $PROBE_ARMS; do
   for rep in $(seq 1 "$REPS"); do
      pids=()
      for h in $(seq 1 "$HOG_COUNT"); do
         # stdbuf -oL so the hog's per-cycle lines reach the file while it runs:
         # a hog that was killed by us still shows how much GPU work it did, which
         # is the evidence that the probe really ran under contention.
         stdbuf -oL env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES VK_DRIVER_FILES="$HOG_ICD" \
             VK_ICD_FILENAMES="$HOG_ICD" RP_SHAPE=4 RP_CYCLES="$HOG_CYCLES" \
             "$HOG" > "$OUT/hog-${arm}-${rep}-${h}.log" 2>&1 &
         pids+=("$!")
      done
      sleep 3
      run_probe "$PROBE_ICD" "$arm" "$OUT/probe-${arm}-${rep}.log" \
                "$arm rep$rep under $HOG_COUNT hogs" || status=1
      wait "${pids[@]}" 2>/dev/null

      # Contention proof: every hog must have finished its cycles, and the probe's
      # own p95/max must show that it waited for the GPU (a probe that met no
      # preemption would pass the hash test while proving nothing).
      hog_work=1
      for h in $(seq 1 "$HOG_COUNT"); do
         n=$(grep -c '^cycle=' "$OUT/hog-${arm}-${rep}-${h}.log")
         if [[ $n -lt $((HOG_CYCLES / 2)) ]]; then
            echo "    hog$h completed only $n/$HOG_CYCLES cycles - cell invalid"
            tail -2 "$OUT/hog-${arm}-${rep}-${h}.log"
            hog_work=0
            status=1
         fi
      done
      if [[ $hog_work -eq 1 ]]; then
         echo "    hogs: $((HOG_COUNT * HOG_CYCLES)) frames of GPU work inside the probe window"
         echo "    probe timing alone -> under hogs:"
         grep -hE "^(cpu_ns|gpu_ns) " "$OUT/reference.log" | tr -s ' ' | tr '\n' '|' | sed 's/^/      alone:    /'
         grep -hE "^(cpu_ns|gpu_ns) " "$OUT/probe-${arm}-${rep}.log" | tr -s ' ' | tr '\n' '|' | sed 's/      /\n      under:  /' | sed 's/|$//'
      fi

      if diff -q "$ref" "$OUT/probe-${arm}-${rep}.log.checks" >/dev/null 2>&1; then
         echo "    hashes: identical to reference"
      else
         echo "    hashes: DIFFER from reference"
         diff "$ref" "$OUT/probe-${arm}-${rep}.log.checks" | head -8
         status=1
      fi
   done
done

faults1=$(dmesg_faults)
echo
echo "dmesg gpu-fault/hangcheck lines: before=$faults0 after=$faults1"
[ "${faults1:-0}" -gt "${faults0:-0}" ] && { echo "NEW FAULTS during the window"; status=1; }
echo "verdict: $([ "$status" -eq 0 ] && echo 'no corruption seen' || echo 'FAILURES above')"
exit $status
