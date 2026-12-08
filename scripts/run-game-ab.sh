#!/bin/bash
# Alternating rounds of two ICDs on one game path, one GPU workload at a time.
#
#   ICD_A=/path/a.json ICD_B=/path/b.json scripts/run-game-ab.sh <label>
#
#   ENV_B="TU_DEBUG=nolrz"   words of VAR=value put in front of that side's launch, for an
#                A/B where the two sides are one driver and a switch instead of two drivers.
#                ENV_A does the same for side A. Both go into the round header and the .info
#                sidecar, so a mixed-env series cannot be read later as a driver comparison.
#
#   SEC=150      seconds per round given to scripts/run-game.sh (plus ~25 s of launch)
#   ORDER=ABBA   the order of rounds inside each repetition; AB and A also make sense
#                ("A" = one round of A, used when the other side was measured earlier)
#   ROUNDS=2     repetitions of ORDER, so ORDER=ABBA with ROUNDS=1 is exactly A B B A
#   HUDSEC=140   seconds of MangoHud logging (keep it below SEC)
#   SHOT_AT=100  take a screenshot this many seconds into each round (empty to skip)
#   SAMPLER=1    record the system side of every round in $OUTDIR/<round>.system.csv
#                (memory pressure, swap, GPU clock); GAME=re4 passes it --match re4.exe
#   GAME=re4     passed through to scripts/run-game.sh (re4|teardown); MATCH=<proc>
#                overrides which process the sampler anchors on
#   CLEAN_TMP=1  empty tmpfs /tmp before the series (default 1; scripts/clean-tmp.sh --all)
#   MIN_AVAIL_GB=5   refuse to start below this much MemAvailable (0 or START_ANYWAY=1 skips it)
#   OUTDIR=$REPO/results/raw/<label>
#
# Rounds are named <label>-<n><side> with a counter that runs across the whole series
# (1a 1b 2b 2a ...).  It used to be <label>-<side><repetition>, which collapsed the
# labels of ABBA onto two files - rounds 3 and 4 overwrote 1 and 2, and what survived
# was one round per side with no way to tell which one.
#
# Rounds alternate because the device drifts: on this handheld the same build measured
# twice in a row differs by up to 35% in the intro window, the GPU is clock-clamped
# while the menu runs, and observed stutter comes and goes between rounds of the same
# driver.  ABBA puts that drift on both sides (docs/analysis.md, section 15).
#
# Each round's MangoHud CSV is moved to $OUTDIR/<name>.csv with a .info sidecar holding
# the ICD path, the sha256 of the driver, the wall-clock start and finish, and the memory
# state at launch; the sampler writes $OUTDIR/system.csv, whose `game_seen` column anchors
# MangoHud's `elapsed` (zero = game process start).  Analyze with
# scripts/game-menu-ab-report.py (menu window), scripts/stutter-report.py and
# scripts/stall-cause-report.py.
#
# Raw output goes to results/raw/ on disk rather than /tmp: /tmp is tmpfs here, so raw
# evidence sitting in it is RAM the game needs, and cleaning /tmp would also destroy the
# evidence of a finished series.  Only curated summaries go to results/.
set -uo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
LABEL="${1:?usage: scripts/run-game-ab.sh <label>}"
SEC="${SEC:-150}"
ORDER="${ORDER:-ABBA}"
ROUNDS="${ROUNDS:-2}"
HUDSEC="${HUDSEC:-140}"
SHOT_AT="${SHOT_AT:-100}"
SAMPLER="${SAMPLER:-1}"
HUD_DIR=/tmp/opencode/mangologs
OUTDIR="${OUTDIR:-$REPO/results/raw/$LABEL}"


ICD_A="${ICD_A:?ICD_A=/path/to/icd.json}"
ICD_B="${ICD_B:?ICD_B=/path/to/icd.json}"

# Two things before the first round: tmpfs is empty and the memory is there.
if [ "${CLEAN_TMP:-1}" = "1" ]; then
   "$REPO/scripts/clean-tmp.sh" || { echo "clean-tmp.sh failed; refusing to start a series into a dirty tmpfs" >&2; exit 3; }
fi

# Memory is part of the measurement, like the clock.  RE4 pages in 5.8-6.7 GiB of the 7.3 GiB
# this unit has and swaps 2.8-3.7 GiB during a run (docs/analysis.md 13.1), so a series started
# with little memory free spends its menu window in reclaim and swap-in rather than in the
# driver: 2026-12-03 lost a four-round RE4 menu series exactly that way (MemAvailable was
# ~3.0 GiB at launch and the data were thrown away, not reported).  tmpfs counts against the
# same RAM, so a stale /tmp/opencode is part of the problem too - see
# docs/a740-code-audit-2026-12-01.md 12.30.
#
# MIN_AVAIL_GB=4 is the precondition; MIN_AVAIL_GB=0 or START_ANYWAY=1 disables it.  5 GiB would be
# the honest number for RE4 and is unreachable on a 7.3 GiB unit with a desktop session, so 4 GiB is
# what "the agent is off and nothing else is loading" looks like here (measured: ~4.3 GiB with the
# agent closed, ~3.0 GiB with it open).  Whether a *window* was memory-bound is not inferred from
# this precondition but read back from the sampler rows of the window itself - see
# scripts/game-menu-ab-report.py, which marks such rounds DIRTY and leaves them out.

MIN_AVAIL_GB="${MIN_AVAIL_GB-4}"
avail_kb=$(awk '/^MemAvailable:/{print $2}' /proc/meminfo)
if [ "${START_ANYWAY:-0}" != 1 ] && [ "$(printf '%s\n%s\n' "$MIN_AVAIL_GB" 0 | sort -g | tail -1)" = "$MIN_AVAIL_GB" ] \
   && [ "$(awk -v a="$avail_kb" -v m="$MIN_AVAIL_GB" 'BEGIN{print (a < m*1048576) ? 1 : 0}')" = 1 ]; then
   echo "not starting: MemAvailable is $((avail_kb / 1048576)) GiB and a game series needs ${MIN_AVAIL_GB} GiB free." >&2
   echo "  Free it first (a stale /tmp/opencode is RAM: du -sh /tmp/opencode; the archive of past raw" >&2
   echo "  logs lives in results/raw/tmp-archive-*/), or set START_ANYWAY=1 to record the series as" >&2
   echo "  low-memory and therefore not a comparison." >&2
   exit 3
fi
echo "== MemAvailable at launch: $((avail_kb / 1024)) MiB (precondition ${MIN_AVAIL_GB} GiB)"

# One GPU workload at a time.  Orphans of an interrupted round are the usual second client, and
# wine services that survived a killed re4.exe keep their device alive, so the next round is not
# the only thing using the GPU.
if pgrep -f 're4\.exe|starfield\.exe|teardown\.exe|proton waitforexitandrun' | grep -vwq "$$"; then
   echo "not starting: a game process is already running:" >&2
   pgrep -af 're4\.exe|starfield\.exe|teardown\.exe|proton waitforexitandrun' | head -4 >&2
   exit 3
fi
orphans=$(pgrep -cf 'winedevice\.exe|wine64\.exe|explorer\.exe' 2>/dev/null || true)
if [ "${orphans:-0}" -gt 0 ]; then
   echo "== warning: $orphans orphaned wine service(s) from an earlier run still hold driver state"
   echo "   (kill them before trusting this series: pkill -f 'wine(device|64)\.exe')"
fi


# The game is chosen by scripts/run-game.sh (GAME=re4|teardown); the sampler has to watch
# the same process it launches, otherwise `game_seen` never appears in system.csv and
# stall-cause-report.py has no anchor to line the frametimes up with.
export GAME="${GAME:-re4}"
case "$GAME" in
   teardown) MATCH_DEFAULT=teardown.exe ;;
   *)        MATCH_DEFAULT=re4.exe ;;
esac
MATCH="${MATCH:-$MATCH_DEFAULT}"

mkdir -p "$OUTDIR"

# The sampler runs per round, into <round>.system.csv (see run_side).  One file over the whole
# series broke twice: `game_seen` was recorded once, so rounds 2..n were lined up against round 1's
# launch, and run-game.sh's end-of-round cleanup killed it, because its own `--match re4.exe` is
# matched by `pkill -f 're4\.exe'` (measured 2026-12-03: system.csv held 101 s of a 926 s series,
# leaving seven rounds with no memory or clock sidecar).

# Anything still in the MangoHud folder belongs to a round that was interrupted.
for stray in "$HUD_DIR"/*.csv; do
   [ -e "$stray" ] || continue
   mv "$stray" "$OUTDIR/abandoned-$(basename "$stray" .csv).csv"
   echo "== moved interrupted csv to $OUTDIR/abandoned-$(basename "$stray" .csv).csv"
done

seq=0

# The two sides are not always two drivers. The interesting questions of the L2/UCHE profile are
# switches inside one driver - TU_DEBUG=nolrz (is LRZ worth its L2 traffic), autotune dumps,
# the depth bucket - and an env override is the only way to A/B them without building twice for
# a flag that will not ship. ENV_A/ENV_B carry that difference as words of VAR=value.
#
# Both are recorded in the round's .info sidecar and printed in the round header: a table that
# compares "driver A" with "driver B plus an env switch" is not comparing drivers, and that is
# the kind of mistake the sidecar exists to make impossible after the fact.
SIDE_ENV=""

# One round's launch, shared by the screenshot and non-screenshot paths.
round_launch() {
   local extra=()
   # shellcheck disable=SC2206  # word splitting is the point: VAR=value VAR2=value2
   [ -n "$SIDE_ENV" ] && extra=($SIDE_ENV)
   env "${extra[@]}" HUDLOG="$HUDSEC" HUDINTERVAL=100 TAG="$1" ICD="$2" \
      "$REPO/scripts/run-game.sh" icd "$SEC" > "$OUTDIR/$1.launch.log" 2>&1
}

run_side() {
   local side="$1" icd="$3"
   local tag="$2$side"
   local so syspid="" rc sysinfo
   # The loop hands out the lowercase side letter (it is what names the round files), while the
   # variables are ENV_A / ENV_B, so the letter is upper-cased here rather than duplicated.
   local env_var="ENV_${side^^}"
   SIDE_ENV="${!env_var:-}"
   local syscsv="$OUTDIR/$tag.system.csv"
   so="$(python3 -c "import json,sys;print(json.load(open('$icd'))['ICD']['library_path'])")"

   echo "== $tag  icd=$icd${SIDE_ENV:+  env=$SIDE_ENV}"
   if [ "$SAMPLER" = "1" ]; then
      python3 "$REPO/scripts/stall-cause-sampler.py" --out "$syscsv" --match "$MATCH" \
         --seconds $((SEC + 90)) > "$OUTDIR/$tag.sampler.log" 2>&1 &
      syspid=$!
   fi

   if [ -n "$SHOT_AT" ]; then
      round_launch "$tag" "$icd" &
      local pid=$!
      sleep "$SHOT_AT"
      spectacle -b -n -o "$OUTDIR/$tag.png" >/dev/null 2>&1
      wait $pid
      rc=$?
   else
      round_launch "$tag" "$icd"
      rc=$?
   fi
   # Stopping the sampler is the only thing that ends its file: it is bounded by --seconds, but the
   # gap between rounds belongs to no round and would otherwise be recorded into this one.
   [ -n "$syspid" ] && { kill "$syspid" 2>/dev/null; wait "$syspid" 2>/dev/null; }
   echo "   launch exit $rc (124 = killed at SEC, expected)"

   local csv
   csv="$(ls -t /tmp/opencode/mangologs/*.csv 2>/dev/null | head -1)"
   if [ -z "$csv" ]; then
      echo "   NO CSV for $tag - MangoHud did not log; see $OUTDIR/$tag.launch.log" >&2
      return 1
   fi
   mv "$csv" "$OUTDIR/$tag.csv"
   sysinfo="$syscsv"
   if [ -s "$syscsv" ]; then
      sysinfo="$syscsv ($(( $(wc -l < "$syscsv") - 1 )) samples)"
   else
      sysinfo="$syscsv (EMPTY: no sampler data for this round)"
   fi
   {
      echo "label:     $tag"
      echo "icd:       $icd"
      echo "env:       ${SIDE_ENV:-<none>}"
      echo "driver:    $so"
      echo "so_sha256: $(sha256sum "$so" | cut -d' ' -f1)"
      echo "csv:       $OUTDIR/$tag.csv"
      echo "system_csv: $sysinfo"
      echo "started:   $START_TS"
      echo "finished:  $(date -Is)"
      echo "gpu_temp_start_C: $(cut -f1 /sys/class/thermal/thermal_zone*/temp 2>/dev/null | head -1 | awk '{printf "%.1f", $1/1000}')"
      # Memory at launch, per round: a round whose window ran in reclaim is not comparable, and
      # the only way to know after the fact is to have written down what the machine had.
      echo "mem_avail_start_MiB: $(awk '/^MemAvailable:/{print int($2/1024)}' /proc/meminfo)"
      echo "swap_used_start_MiB: $(awk '/^SwapTotal:/{t=$2}/^SwapFree:/{f=$2}END{print int((t-f)/1024)}' /proc/meminfo)"
      echo "tmp_used_MiB: $(df -k /tmp | awk 'NR==2{print int($3/1024)}')"
   } > "$OUTDIR/$tag.info"
   echo "   csv: $OUTDIR/$tag.csv"
}

for rep in $(seq 1 "$ROUNDS"); do
   for slot in $(printf '%s' "$ORDER" | sed 's/./& /g'); do
      seq=$((seq + 1))
      START_TS="$(date -Is)"
      case "$slot" in
         a|A) run_side a "$seq" "$ICD_A" ;;
         b|B) run_side b "$seq" "$ICD_B" ;;
         *)   echo "ORDER may only contain A and B (got '$ORDER')" >&2; exit 2 ;;
      esac
      sleep 10
      # The precondition can rot during a series: the game is the largest consumer and does not
      # return all of its pages at exit, so memory is recorded between rounds too.
      echo "   mem between rounds: $(awk '/^MemAvailable:/{printf "%d MiB available", $2/1024}' /proc/meminfo), $(awk '/^SwapTotal:/{t=$2}/^SwapFree:/{f=$2}END{printf "%d MiB swap used", (t-f)/1024}' /proc/meminfo), /tmp $(df -k /tmp | awk 'NR==2{printf "%d MiB", $3/1024}')"
   done
done

echo "== rounds in $OUTDIR"
ls -1 "$OUTDIR"/*.csv 2>/dev/null
echo "analyze: scripts/game-menu-ab-report.py $OUTDIR          # RE4 menu window: p25 + clock + memory"
echo "         scripts/stutter-report.py $OUTDIR/*.csv"
echo "         scripts/stall-cause-report.py $OUTDIR/1a.csv --system $OUTDIR/1a.system.csv"
