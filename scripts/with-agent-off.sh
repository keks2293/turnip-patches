#!/usr/bin/env bash
# Runs an arbitrary command with the agent turned off, and brings the agent back when it finishes.
#
#   scripts/with-agent-off.sh [options] -- <command...>
#
# Why this exists: measurements on this unit need memory the agent occupies.  The board has
# 7.3 GiB and RE4 alone touches 5.8-6.7 GiB of it (docs/analysis.md 13.1), while opencode holds
# about 1.4 GiB (TUI + `opencode serve` + its MCP children), so a series measured with the agent
# open is a measurement of memory reclaim - 2026-12-03 lost a four-round RE4 menu series that way
# (docs/a740-code-audit-2026-12-01.md 12.30).  This script is the general answer: it stops the
# agent, runs whatever you asked for, and reopens the agent afterwards, by itself.
#
# Examples:
#
#   # game A/B series, then its report, with the agent off
#   scripts/with-agent-off.sh --label re4menu --min-avail 4 -- bash -c '
#       ICD_A=$PWD/out/msaa-store-0048/freedreno_icd.hostout.json \
#       ICD_B=/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json \
#       SEC=100 HUDSEC=95 SHOT_AT=45 ORDER=ABBA ROUNDS=2 scripts/run-game-ab.sh re4menu &&
#       scripts/game-menu-ab-report.py results/raw/re4menu'
#
#   # a GPU benchmark that needs a quiet box
#   scripts/with-agent-off.sh --label rp-run -- bash -c 'scripts/run-rp-bench-ab.sh ...'
#
#   # anything at all, with a hard timer so the agent always returns
#   scripts/with-agent-off.sh --grace 10 --max-total 600 -- make -C build
#
# Options:
#   --label NAME      names the run (default with-agent-off-<UTC timestamp>)
#   --out-dir DIR     where the log and the plan go (default results/raw/<label>)
#   --grace SEC       seconds between starting this script and stopping the agent (default 25,
#                     enough for the current turn to finish printing)
#   --min-avail GB    wait until MemAvailable reaches this before running the command (default 0)
#   --wait-mem SEC    how long to wait for that memory (default 600); on timeout the agent is
#                     restarted and nothing runs
#   --max-total SEC   hard timer around the command; the agent returns at the end of it no matter
#                     what the command is doing (default 2400, 0 = no timer)
#   --clean-tmp       empty tmpfs /tmp first (scripts/clean-tmp.sh), it is the same RAM
#   --keep-agent-on   do not stop the agent, just run the command detached (still reopens nothing)
#   --no-restart      leave the agent closed when the command finishes
#
# What is on disk when it is over, in $OUTDIR:
#   with-agent-off.log      the runner's own log, and the command's stdout/stderr
#   agent-off-plan.txt      what was stopped, the command, the resume line, the timers
#   command-exit.txt        exit code and duration of the command
#
# Risks, stated because they are real: the conversation is stopped mid-turn, so anything not
# already written to disk is gone (the session itself survives - `opencode --session <id>` reads
# it back from ~/.local/share/opencode).  Reopening needs a graphical session; if the terminal
# does not appear, the resume line is printed in the log and in agent-off-plan.txt.
set -uo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"

LABEL=""
OUTDIR=""
AGENT_GRACE=25
MIN_AVAIL_GB=0
WAIT_MEM_S=600
MAX_TOTAL_S=2400
CLEAN_TMP=0
KEEP_AGENT_ON=0
NO_RESTART=0

while [ "$#" -gt 0 ]; do
   case "$1" in
      --label) LABEL="$2"; shift 2 ;;
      --out-dir) OUTDIR="$2"; shift 2 ;;
      --grace) AGENT_GRACE="$2"; shift 2 ;;
      --min-avail) MIN_AVAIL_GB="$2"; shift 2 ;;
      --wait-mem) WAIT_MEM_S="$2"; shift 2 ;;
      --max-total) MAX_TOTAL_S="$2"; shift 2 ;;
      --clean-tmp) CLEAN_TMP=1; shift ;;
      --keep-agent-on) KEEP_AGENT_ON=1; shift ;;
      --no-restart) NO_RESTART=1; shift ;;
      --) shift; break ;;
      -*) echo "unknown option '$1' (see the header of $0)" >&2; exit 2 ;;
      *) break ;;
   esac
done

[ "$#" -gt 0 ] || { echo "no command given: scripts/with-agent-off.sh [options] -- <command...>" >&2; exit 2; }

LABEL="${LABEL:-with-agent-off-$(date -u +%Y%m%dT%H%M%SZ)}"
OUTDIR="${OUTDIR:-$REPO/results/raw/$LABEL}"
mkdir -p "$OUTDIR"

if [ "$CLEAN_TMP" = 1 ] && case "$OUTDIR" in /tmp*) true ;; *) false ;; esac; then
   echo "--clean-tmp would delete its own log: $OUTDIR is under /tmp, choose --out-dir elsewhere" >&2
   exit 2
fi

PLAN="$OUTDIR/agent-off-plan.txt"
LOG="$OUTDIR/with-agent-off.log"
RUNNER="$OUTDIR/agent-off-runner.sh"
PIDS="$OUTDIR/agent-off.pids"
SESSION="${OPENCODE_SESSION_ID:-}"
WORKDIR="$PWD"
if [ -n "$SESSION" ]; then
   RESUME="opencode --session $SESSION"
else
   RESUME="opencode --continue"
fi
avail_now=$(awk '/^MemAvailable:/{print int($2/1024)}' /proc/meminfo)

# The agent processes: the TUI, the background service it hosts, the pty daemon.  Matched on the
# executable rather than on a substring, because a shell that only mentions "opencode serve" in
# its command line (a grep, an awk program, this script's own argument list) is not the agent.
ps -eo pid=,args= | awk '
   {
      pid = $1
      cmd = $0; sub(/^[ \t]*[0-9]+[ \t]+/, "", cmd)
      exe = cmd; split(exe, w, " "); exe = w[1]; sub(/.*\//, "", exe)
      if (exe != "opencode" && exe != "opencode-pty") next
      if (cmd ~ /with-agent-off\.sh/) next
      print pid
   }' > "$PIDS"

if [ "$KEEP_AGENT_ON" != 1 ] && [ ! -s "$PIDS" ]; then
   echo "no opencode process found to stop; run the command directly, or with --keep-agent-on" >&2
   exit 2
fi

{
   echo "label:       $LABEL"
   echo "started:     $(date -Is)"
   printf 'command:     '
   printf '%q ' "$@"
   echo
   echo "agent pids:  $(tr '\n' ' ' < "$PIDS")"
   echo "resume:      cd $WORKDIR && $RESUME"
   echo "memory:      ${avail_now} MiB available now; wait for ${MIN_AVAIL_GB} GiB, up to ${WAIT_MEM_S}s"
   echo "agent off:   ${AGENT_GRACE}s after this was written (clean-tmp=$CLEAN_TMP, keep-on=$KEEP_AGENT_ON)"
   echo "agent back:  $([ "$NO_RESTART" = 1 ] && echo "not restarted (--no-restart)" || echo "when the command ends or after ${MAX_TOTAL_S}s")"
   echo "log:         $LOG"
} > "$PLAN"
cat "$PLAN"

# The command and the environment are handed over through files and exported variables: the runner
# outlives this shell and the agent that started it.
printf '%s\0' "$@" > "$OUTDIR/command.nul"
export REPO LABEL OUTDIR AGENT_GRACE MIN_AVAIL_GB WAIT_MEM_S MAX_TOTAL_S WAO_CLEAN_TMP="$CLEAN_TMP"
export KEEP_AGENT_ON NO_RESTART WORKDIR RESUME
export WAYLAND_DISPLAY="${WAYLAND_DISPLAY:-wayland-1}" DISPLAY="${DISPLAY:-:0}"

cat > "$RUNNER" <<'RUNNER_EOF'
set -uo pipefail
log() { echo "[$(date +%H:%M:%S)] $*"; }

cmd_alive() { while read -r pid; do kill -0 "$pid" 2>/dev/null && return 0; done \
   < "$OUTDIR/agent-off.pids"; return 1; }

stop_agent() {
   [ "$KEEP_AGENT_ON" = 1 ] && { log "keep-agent-on: the agent is left running"; return; }
   log "stopping the agent: $(tr '\n' ' ' < "$OUTDIR/agent-off.pids")"
   while read -r pid; do kill -TERM "$pid" 2>/dev/null; done < "$OUTDIR/agent-off.pids"
   for _ in 1 2 3 4 5 6 7 8 9 10; do
      cmd_alive || break
      sleep 2
   done
   while read -r pid; do kill -KILL "$pid" 2>/dev/null; done < "$OUTDIR/agent-off.pids"
   sleep 3
   log "agent stopped, MemAvailable $(awk '/^MemAvailable:/{print int($2/1024)}' /proc/meminfo) MiB"
}

restart_agent() {
   [ "$NO_RESTART" = 1 ] && { log "no-restart: the agent stays closed, resume with:  $RESUME"; return; }
   if [ "${stopped_agent:-0}" != 1 ]; then
      log "the agent was never stopped, so nothing is reopened"
      return
   fi
   log "reopening the agent: cd $WORKDIR && $RESUME"
   if command -v konsole >/dev/null 2>&1; then
      setsid konsole -e bash -lc "cd '$WORKDIR' && $RESUME" >/dev/null 2>&1 &
   elif command -v xterm >/dev/null 2>&1; then
      setsid xterm -e bash -lc "cd '$WORKDIR' && $RESUME" >/dev/null 2>&1 &
   else
      log "no konsole or xterm found"
   fi
   sleep 3
   log "if no window appeared: open a terminal and run  cd $WORKDIR && $RESUME"
}

run_command() {
   # The command was stored NUL-separated so quoting survives.
   local argv=()
   while IFS= read -r -d '' part; do argv+=("$part"); done < "$OUTDIR/command.nul"
   log "running: ${argv[*]}"
   local start rc end
   start=$(date +%s)
   if [ "$MAX_TOTAL_S" -gt 0 ]; then
      timeout --foreground --signal=TERM "$MAX_TOTAL_S" "${argv[@]}"
   else
      "${argv[@]}"
   fi
   rc=$?
   end=$(date +%s)
   echo "rc=$rc duration_s=$(( end - start )) started=$(date -Is -d "@$start") finished=$(date -Is -d "@$end")  # ${argv[*]}" \
      > "$OUTDIR/command-exit.txt"
   cat "$OUTDIR/command-exit.txt"
   log "command exited rc=$rc after $(( end - start ))s"
   return $rc
}

log "runner in its own session (pid $$)"
stopped_agent=0
sleep "$AGENT_GRACE"
if [ "$KEEP_AGENT_ON" != 1 ]; then
   stop_agent
   stopped_agent=1
else
   log "keep-agent-on: the agent is left running"
fi

if [ "$MIN_AVAIL_GB" != 0 ]; then
   deadline=$(( $(date +%s) + WAIT_MEM_S ))
   while :; do
      avail=$(awk '/^MemAvailable:/{print $2}' /proc/meminfo)
      [ "$(awk -v a="$avail" -v m="$MIN_AVAIL_GB" 'BEGIN{print (a >= m*1048576) ? 1 : 0}')" = 1 ] && break
      if [ "$(date +%s)" -ge "$deadline" ]; then
         log "giving up: only $((avail / 1024)) MiB available after ${WAIT_MEM_S}s of waiting"
         echo "no-run: memory never reached ${MIN_AVAIL_GB} GiB" > "$OUTDIR/command-exit.txt"
         restart_agent
         exit 3
      fi
      log "waiting for memory: $((avail / 1024)) MiB available, need ${MIN_AVAIL_GB} GiB"
      sleep 10
   done
   log "memory ok: $((avail / 1024)) MiB available"
fi

if [ "$WAO_CLEAN_TMP" = 1 ] && [ -x "$REPO/scripts/clean-tmp.sh" ]; then
   "$REPO/scripts/clean-tmp.sh" || log "clean-tmp.sh exited $?, continuing"
   # The command may be run-game-ab.sh, which cleans again by default: this is its own cleaning.
   export CLEAN_TMP=0
fi

run_command
rc=$?
restart_agent
exit $rc
RUNNER_EOF

setsid nohup bash "$RUNNER" >> "$LOG" 2>&1 < /dev/null &
echo "== runner pid $!  (its own session: it survives the agent it is about to stop)"
if [ "$KEEP_AGENT_ON" = 1 ]; then
   echo "== --keep-agent-on: the agent keeps running, nothing will be reopened at the end"
else
   echo "== the agent stops in ${AGENT_GRACE}s; it comes back when the command ends"
   echo "   (or after ${MAX_TOTAL_S}s).  If it does not:  cd $WORKDIR && $RESUME"
fi
echo "== follow:  tail -f $LOG"
