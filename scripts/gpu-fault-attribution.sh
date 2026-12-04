#!/bin/bash
# Attribute GPU faults (dmesg "gpu fault" + "hangcheck recover") to a scenario and a driver.
#
# Why this exists: while looking for preemption pressure I started a second GPU process and
# killed it with SIGTERM when I was done with it.  dmesg then filled up with
#
#   adreno 3d00000.gpu: [drm:a6xx_irq] *ERROR* gpu fault ring 2 ... status 00E504E7
#   msm_dpu ...: hangcheck recover!  offending task: a740-rp-bench
#
# which means two things at once: (a) a hangcheck recovery resets the GPU, so any timing
# measured across one is garbage, and (b) a correctness run "under pressure" that overlapped a
# recovery is not evidence about preemption either.  Before either number is trusted the fault
# has to be pinned to a scenario.
#
# The hypothesis being tested is that the trigger is *killing a client with GPU work in
# flight*, not concurrency and not the driver under test - so every scenario is run twice, once
# to completion and once killed, on the stock ICD as a control.
#
#   scripts/gpu-fault-attribution.sh
#   PHASES="stock_kill base_kill cand_kill"     subset to run
#   REPEATS=3                                   kills per scenario
#
# Faults are counted from dmesg around each phase and each fault is charged to the phase whose
# kernel-time window covers it.
set -uo pipefail

REPO=${REPO:-/var/home/armada/opencode/turnip-patches}
STOCK=/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json
BASE=$REPO/out/mode-replay-k2m/freedreno_icd.hostout.json
CAND=$REPO/out/tile-end-nowait/freedreno_icd.hostout.json
PROBE=${PROBE:-/var/home/armada/opencode/build/a740-tile-resolve-probe}
HOG=${HOG:-/var/home/armada/opencode/build/a740-rp-bench}
OUT=${OUT:-/tmp/opencode/fault-attribution}
REPEATS=${REPEATS:-3}
KILL_AFTER=${KILL_AFTER:-20}
mkdir -p "$OUT"
PHASES=${PHASES:-stock_run stock_kill base_run base_kill cand_run cand_kill multi_run multi_kill}

BOOT_WALL=$(python3 -c "import time;print(time.time() - float(open('/proc/uptime').read().split()[0]))")
grep_faults() { dmesg 2>/dev/null | grep -c 'gpu fault'; }
TOTAL0=$(grep_faults)
printf 'boot wall %.2f, faults at start: %s\n\n' "$BOOT_WALL" "$TOTAL0"

# Faults whose kernel timestamp falls in [u0, u1], printed with wall time and offending task.
faults_in() { # u0 u1
   dmesg 2>/dev/null | grep -E 'gpu fault|offending task' |
      python3 -c "
import sys
boot = $BOOT_WALL
u0, u1 = $u0, $u1
n = 0
for line in sys.stdin:
    if not line.startswith('['):
        continue
    ts = float(line[1:line.index(']')])
    if u0 - 0.5 <= ts <= u1 + 0.5:
        n += 1
        txt = line[line.index('] ') + 2:].rstrip()
        tag = 'FAULT  ' if 'gpu fault' in txt else '       '
        print(f'      {tag} kernel {ts:.1f}  wall {boot + ts:.0f}  {txt[:110]}')
print(f'      {n} lines in window')
"
}

phase() { # label icd kill_after_seconds n_procs shape use_probe
   local label=$1 icd=$2 kill=$3 nprocs=$4 shape=$5 probe=$6
   local u0=$(cut -d' ' -f1 /proc/uptime) f0=$(grep_faults)
   printf '== %-12s %s proc(s), shape %s%s, %s\n' "$label" "$nprocs" "$shape" \
      "$([ "$probe" = 1 ] && echo ' + correctness probe')" \
      "$([ "$kill" = 0 ] && echo 'runs to completion' || echo "SIGTERM after ${kill}s")"

   # A killed run never reaches its cycle count, so it can ask for an unbounded one; a run
   # that must finish has to ask for a small one, or the phase measures how long patience is.
   local cycles=100000
   [ "$kill" = 0 ] && cycles=3000
   local iters=100000
   [ "$kill" = 0 ] && iters=300

   local pids=()
   for i in $(seq "$nprocs"); do
      if [ "$i" = "$nprocs" ] && [ "$probe" = 1 ]; then
         VK_DRIVER_FILES="$icd" env TU_AUTOTUNE_ALGO=prefer_gmem W=2560 H=1440 PASSES=5 ITER=$iters \
            "$PROBE" >"$OUT/$label-$i.log" 2>&1 &
      else
         VK_DRIVER_FILES="$icd" env TU_AUTOTUNE_ALGO=prefer_gmem RP_SHAPE=$shape RP_CYCLES=$cycles \
            "$HOG" >"$OUT/$label-$i.log" 2>&1 &
      fi
      pids+=($!)
   done

   if [ "$kill" = 0 ]; then
      for p in "${pids[@]}"; do wait "$p" 2>/dev/null; done
   else
      sleep "$kill"
      # exactly what the pressure script did: terminate a client that has GPU work in flight
      kill -TERM "${pids[@]}" 2>/dev/null
      sleep 2
      kill -KILL "${pids[@]}" 2>/dev/null
      wait 2>/dev/null
      # the kernel prints the fault a moment after the client dies
      sleep 3
   fi

   local u1=$(cut -d' ' -f1 /proc/uptime) f1=$(grep_faults)
   printf '   wall %.0f..%.0f  faults +%d\n' "$u0" "$u1" "$((f1 - f0))"
   faults_in "$u0" "$u1"
   echo
}

for p in $PHASES; do
   case $p in
      stock_run)  phase stock-run  "$STOCK" 0 1 2 0 ;;
      stock_kill) for i in $(seq "$REPEATS"); do phase "stock-kill$i" "$STOCK" "$KILL_AFTER" 1 2 0; done ;;
      base_run)   phase base-run   "$BASE"  0 1 2 0 ;;
      base_kill)  for i in $(seq "$REPEATS"); do phase "base-kill$i"  "$BASE"  "$KILL_AFTER" 1 2 0; done ;;
      cand_run)   phase cand-run   "$CAND"  0 1 2 0 ;;
      cand_kill)  for i in $(seq "$REPEATS"); do phase "cand-kill$i"  "$CAND"  "$KILL_AFTER" 1 2 0; done ;;
      multi_run)  phase multi-run  "$BASE"  0 3 2 1 ;;
      multi_kill) for i in $(seq "$REPEATS"); do phase "multi-kill$i" "$BASE"  "$KILL_AFTER" 3 2 1; done ;;
   esac
done

echo "total faults now: $(grep_faults) (was $TOTAL0)"
echo
echo "Reading: faults only after *-kill, on every driver including the stock ICD, indict the"
echo "scenario (a client killed with work in flight), not the driver.  Faults after *_run, or"
echo "after cand-kill but not stock-kill/base-kill, indict the driver or the patch."
