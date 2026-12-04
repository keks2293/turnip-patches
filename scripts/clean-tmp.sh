#!/usr/bin/env bash
# Empties tmpfs /tmp before a measurement, keeping only what the running session needs.
#
# /tmp is tmpfs here, so everything kept in it is RAM the GPU workload cannot use, and RAM is
# the constraint on this unit: RE4 touches 5.8-6.7 GiB of the 7.3 GiB the board has and swaps
# during a run (docs/analysis.md 13.1).  A game series started with a full tmpfs measures memory
# reclaim, not the driver - 2026-12-03 lost a four-round RE4 menu series that way, see
# docs/a740-code-audit-2026-12-01.md 12.30.
#
#   scripts/clean-tmp.sh            # clean, keeping ccache and the Mesa build dirs
#   scripts/clean-tmp.sh --all      # those too (the next build relinks from scratch)
#   scripts/clean-tmp.sh --root     # also remove stale entries owned by root
#   CLEAN_TMP=0 scripts/run-game-ab.sh ...    # the harness skips this step
#
# What is never touched: X/Wayland/PipeWire/systemd-private/sddm sockets (deleting them kills the
# desktop session), anything an existing process still has open, the entries of the tooling that
# is running right now (opencode's own bun sockets and pty directory), and files owned by another
# user unless --root.  The ownership rule is not paranoia: /tmp/_MEI00000895FxE7Kt, the largest
# single entry on this host at 81 MiB, is the live PyInstaller directory of Decky's PluginLoader,
# and removing it breaks the Steam Deck UI.
#
# Raw evidence does not live in /tmp, so cleaning it cannot destroy a result: game and bench
# series write to results/raw/ on disk.  Old /tmp evidence was archived to
# results/raw/tmp-archive-2026-12-03/ before it was removed.
set -euo pipefail

ALL=0
ROOT=0
for arg in "$@"; do
   case "$arg" in
      --all) ALL=1 ;;
      --root) ROOT=1 ;;
      *) echo "unknown option '$arg' (expected --all or --root)" >&2; exit 2 ;;
   esac
done


# A measurement in flight would lose its scratch files.  Only real GPU clients count, and this
# script's own ancestors do not: run-game-ab.sh calls clean-tmp.sh, so the harness would otherwise
# refuse to start ("a740-" and script names also show up in the command lines of unrelated shells
# that merely mention them, which is the same trap stall-cause-sampler.py documents).
ancestors=""
p=$$
while [ -n "$p" ] && [ "$p" -gt 1 ] && [ -r "/proc/$p/stat" ]; do
   ancestors="$ancestors $p"
   p=$(awk '{print $4}' "/proc/$p/stat" 2>/dev/null)
done
conflict=$(ps -eo pid=,args= | awk -v anc="$ancestors" '
   BEGIN { n = split(anc, a, " "); for (i = 1; i <= n; i++) skip[a[i]] = 1 }
   {
      pid = $1
      cmd = $0; sub(/^[ \t]*[0-9]+[ \t]+/, "", cmd)
      if (pid in skip) next
      exe = cmd; sub(/^[^ ]*\/?/, "", exe); split(exe, w, " "); exe = w[1]
      sub(/.*\//, "", exe)
      if (cmd ~ /(re4|starfield|teardown|mi-side)\.exe/ || cmd ~ /proton waitforexitandrun/) { print pid, cmd; next }
      if (exe == "run-game-ab.sh" || exe == "run-game.sh") { print pid, exe; next }
      if (exe ~ /^a740-/) { print pid, exe; next }
   }')
if [ -n "$conflict" ]; then
   echo "a GPU workload is running - clean /tmp after it finishes:" >&2
   printf '%s\n' "$conflict" | head -5 >&2
   exit 3
fi


# Entries that live in tmpfs and belong to the display/session, not to measurements.
PROTECT='^(\.X11-unix|\.XIM-unix|\.ICE-unix|\.font-unix|\.X[0-9]+-lock|\.X[0-9]+-auth|wayland-|pipewire-[0-9]|pulse-|systemd-private-|sddm-|dbus-|\.org\.kde\.|plasma-|\.bun-|opencode-pty-|plugin_socket_|steam|\.steam|\.com\.valvesoftware|\.wine-|pressure-vessel-|mangohud\.|gamescope-)'

# Entries with an open file descriptor must stay; lsof is available on this host.
OPEN_RE='(^$)'
if command -v lsof >/dev/null 2>&1; then
   tops=$(lsof +D /tmp -Fn 2>/dev/null | sed -n 's/^n//p' | awk -F/ 'NF>2{print $4}' | sort -u || true)
   if [ -n "$tops" ]; then
      OPEN_RE="^($(printf '%s\n' "$tops" | sed 's/[][\.^$*+?(){}|]/\\&/g' | paste -sd'|'))$"
   fi
fi

# Build caches are expensive but not part of a measurement; kept unless --all.
KEEP_RE='^(ccache|mesa27-.*-build|build-a740)$'

freed_before=$(df -k /tmp | awk 'NR==2{print $3}')
removed=0
skipped=()

# drop ENTRY REASON-IF-KEPT: never let rm spam the terminal, a permission problem is one line.
drop() {
   local entry="$1"
   local owner
   owner=$(stat -c %U "$entry" 2>/dev/null || echo '?')
   if [ "$owner" != "$(id -un)" ]; then
      if [ "$ROOT" = 1 ]; then
         # shellcheck disable=SC2015
         printf 'armada\n' | sudo -S rm -rf -- "$entry" 2>/dev/null \
            && { removed=$((removed + 1)); return; }
      fi
      skipped+=("${entry#/tmp/}(owner:$owner)")
      return
   fi
   if rm -rf -- "$entry" 2>/dev/null; then removed=$((removed + 1)); else
      skipped+=("${entry#/tmp/}(rm failed, nonempty sticky dir?)")
   fi
}

while IFS= read -r entry; do
   name=${entry#/tmp/}
   if printf '%s' "$name" | grep -Eq "$PROTECT"; then skipped+=("$name(session)"); continue; fi
   if printf '%s' "$name" | grep -Eq "$OPEN_RE"; then skipped+=("$name(open)"); continue; fi
   if [ "$ALL" != 1 ] && printf '%s' "$name" | grep -Eq "$KEEP_RE"; then
      skipped+=("$name(cache)"); continue
   fi
   # /tmp/opencode/<x> is one directory whose children are individually kept or dropped.
   if [ "$name" = "opencode" ] && [ "$ALL" != 1 ]; then
      while IFS= read -r sub; do
         sname=${sub#/tmp/opencode/}
         printf '%s' "$sname" | grep -Eq "$KEEP_RE" && { skipped+=("opencode/$sname(cache)"); continue; }
         drop "$sub"
      done < <(find /tmp/opencode -mindepth 1 -maxdepth 1)
      continue
   fi
   drop "$entry"
done < <(find /tmp -mindepth 1 -maxdepth 1)

freed_after=$(df -k /tmp | awk 'NR==2{print $3}')
echo "== removed $removed entries from /tmp"
if [ ${#skipped[@]} -gt 0 ]; then
   printf '%s\n' "${skipped[@]}" | sed 's/^.*(\(.*\))$/\1/' | sort | uniq -c |
      awk '{printf "   kept %d entries (%s)\n", $1, $2}'
   # Naming the ones a later reader may care about: caches and anything that refused to go.
   printf '%s\n' "${skipped[@]}" | grep -Ev '\(session\)|\(open\)' |
      sed 's/^/   kept: /'
fi
echo "== /tmp: $((freed_before / 1024)) MiB -> $((freed_after / 1024)) MiB used"
echo "== MemAvailable: $(awk '/^MemAvailable:/{printf "%d MiB (%.1f GiB)", $2/1024, $2/1048576}' /proc/meminfo)"
