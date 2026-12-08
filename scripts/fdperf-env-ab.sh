#!/usr/bin/env bash
# fdperf-env-ab.sh - GPU counter windows on both sides of an environment switch, one game launch
# per side.
#
#   scripts/fdperf-env-ab.sh <label> [VAR=value ...]     (the switch; default TU_DEBUG=nolrz)
#
# Why a separate script from scripts/run-game-ab.sh: that one measures frames and needs clean
# memory, and RE4 does not give clean memory on this board - every round of
# results/raw/re4-lrz-ab (2026-12-08) carried direct reclaim inside the 40-50 s window (pgscan
# 40-76 k, PSI memory 3.7-6.1 %, min MemAvailable 456-578 MiB) with the agent stopped and 5.1 GiB
# free at launch. A counter ratio does not need that: bytes moved, primitives killed and pixels
# shaded per frame are the same numbers whether the frame took 38 ms or 60 ms, so the question
# ("what does this switch change in the GPU's work") is answerable where the fps A/B is not.
#
# The two sides are two game processes, not two rounds of one: TU_DEBUG is read once at instance
# create, so a switch of that kind cannot be flipped between windows inside a session.
#
# Each side writes, into $OUTDIR:
#   <side>.launch.log     run-game.sh's own output, including the driver it loaded
#   <side>.env            the environment of that side, verbatim, empty for the untouched side
#   <side>.fdperf.txt     the counter windows (see the cfg's header for what each line means)
#   <side>.system.csv     1 Hz MemAvailable, swap, PSI memory, pgscan, GPU clock
#   <side>.csv            the MangoHud frametime log of that side, for the per-frame normalisation
#
# Read it back per frame, not per second: divide the counters by that side's own fps over the same
# elapsed span, otherwise a window that ran in reclaim is compared against one that did not.
#
# Controls that decide whether the run means anything:
#   * the switch must be visible in the counters. For TU_DEBUG=nolrz every LRZ selector has to
#     collapse to ~0 on the side that carries it; if it does not, the environment never reached
#     the driver and the rest of the file is decoration;
#   * both sides at the same clock (the cfg's CP counter0 is fdperf's frequency, and
#     gpu_hz in the sidecar says the same thing from sysfs);
#   * a side whose window held reclaim or a scene change is labelled, not averaged away - that is
#     what the sidecar is for.
#
# Env:
#   SEC=170       the game's own timer per side (run-game.sh's second argument)
#   LEAD=90       seconds from launch until the window opens (past the intro, into the menu)
#   WINDOW=70     the window length; LEAD + WINDOW must stay below SEC
#   CFG=tools/fdperf/fdperf.cfg-lrz
#   GAME=re4 MODE=release    passed to scripts/run-game.sh
#   OUTDIR=$REPO/results/raw/<label>
set -uo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
LABEL="${1:?usage: scripts/fdperf-env-ab.sh <label> [VAR=value ...]}"
shift
if [ "$#" -gt 0 ]; then
   SWITCH=("$@")
else
   SWITCH=("TU_DEBUG=nolrz")
fi

SEC="${SEC:-170}"
LEAD="${LEAD:-90}"
WINDOW="${WINDOW:-70}"
CFG="${CFG:-tools/fdperf/fdperf.cfg-lrz}"
# Exported, not just local: scripts/run-game.sh falls back to its menu when GAME is unset, and a
# menu with no terminal is a silent default - the wrong game would still produce two clean-looking
# windows of counters.
export GAME="${GAME:-re4}"
MODE="${MODE:-release}"
OUTDIR="${OUTDIR:-$REPO/results/raw/$LABEL}"

cd "$REPO" || exit 1
if (( LEAD + WINDOW >= SEC )); then
   echo "LEAD ($LEAD) + WINDOW ($WINDOW) must stay below SEC ($SEC): the window has to close" >&2
   echo "before run-game.sh's own timer kills the game." >&2
   exit 2
fi
[ -f "$CFG" ] || { echo "no cfg: $CFG" >&2; exit 2; }

if pgrep -f 're4\.exe|starfield\.exe|teardown\.exe|proton waitforexitandrun' | grep -vwq "$$"; then
   echo "not starting: a game process is already running:" >&2
   pgrep -af 're4\.exe|starfield\.exe|teardown\.exe|proton waitforexitandrun' | head -4 >&2
   exit 3
fi

mkdir -p "$OUTDIR"
for stray in /tmp/opencode/mangologs/*.csv; do
   [ -e "$stray" ] || continue
   mv "$stray" "$OUTDIR/abandoned-$(basename "$stray" .csv).csv"
   echo "== moved interrupted csv to $OUTDIR/abandoned-$(basename "$stray" .csv).csv"
done

run_side() {
   local side="$1"; shift
   local envline=""
   [ "$#" -gt 0 ] && envline="$*"

   printf '%s\n' "$envline" > "$OUTDIR/$side.env"
   echo "== side $side  env=[${envline:-none}]  cfg=$CFG"
   echo "   mem at launch: $(awk '/^MemAvailable/{printf "%.0f MiB", $2/1024}' /proc/meminfo)," \
        "swap $(awk '/^SwapTotal/{t=$2}/^SwapFree/{f=$2}END{printf "%.0f MiB", (t-f)/1024}' /proc/meminfo)"

   # MangoHud has to stop logging before the game is killed, and a short SEC (a dry run of this
   # script) must not hand it a negative log duration.
   local hudsec=$(( SEC - 10 ))
   (( hudsec >= 5 )) || hudsec=$SEC

   # shellcheck disable=SC2086  # the side's environment is a word list on purpose
   env $envline HUDLOG="$hudsec" HUDINTERVAL=100 TAG="$side" \
      "$REPO/scripts/run-game.sh" "$MODE" "$SEC" > "$OUTDIR/$side.launch.log" 2>&1 &
   local gamepid=$!

   ( for ((i = 0; i < SEC + 60; i++)); do
        printf '%s avail_MiB=%s swap_MiB=%s psi_mem_some_avg10=%s pgscan_cum=%s gpu_hz=%s\n' \
           "$(date +%s.%3N)" \
           "$(awk '/^MemAvailable/{printf "%.0f", $2/1024}' /proc/meminfo)" \
           "$(awk '/^SwapTotal/{t=$2}/^SwapFree/{f=$2}END{printf "%.0f", (t-f)/1024}' /proc/meminfo)" \
           "$(awk '/^some/{for(i=1;i<=NF;i++) if($i ~ /^avg10=/){sub("avg10=","",$i); printf "%s", $i}}' \
                /proc/pressure/memory)" \
           "$(awk '/pgscan_direct|pgscan_kswapd|pgscan_direct_bg|pgscan_kswapd_bg/{s+=$2} END{printf "%.0f", s}' /proc/vmstat)" \
           "$(cat /sys/class/devfreq/3d00000.gpu/cur_freq 2>/dev/null)"
        sleep 1
     done > "$OUTDIR/$side.system.txt" ) &
   local syspid=$!

   # The sampler is bounded by WINDOW, not by the game: it opens after the intro has run and
   # closes while the game is still in the same scene, so both sides are sampled at the same
   # distance from their own launch.
   sleep "$LEAD"
   echo "   window: ${WINDOW}s from $(date +%s.%3N)"
   scripts/fdperf-sample.sh "$WINDOW" 1000 "$OUTDIR/$side.fdperf.txt" "$CFG" \
      > "$OUTDIR/$side.fdperf.sampler.log" 2>&1
   echo "   window closed $(date +%s.%3N): $(grep -c '^=== sample' "$OUTDIR/$side.fdperf.txt" 2>/dev/null) samples"

   wait "$gamepid"; local rc=$?
   wait "$syspid" 2>/dev/null
   echo "   game exit $rc (124 = its own timer, expected)"

   local csv
   csv="$(ls -t /tmp/opencode/mangologs/*.csv 2>/dev/null | head -1)"
   if [ -n "$csv" ]; then
      mv "$csv" "$OUTDIR/$side.csv"
      echo "   csv: $OUTDIR/$side.csv"
   else
      echo "   NO CSV for $side - MangoHud did not log; see $OUTDIR/$side.launch.log" >&2
   fi
}

run_side a
run_side b "${SWITCH[@]}"

echo "== both sides in $OUTDIR"
echo "   per-frame normalisation: divide each counter by that side's own fps over the same span;"
echo "   the switch control is the LRZ selectors (tools/fdperf/fdperf.cfg-lrz header)."
