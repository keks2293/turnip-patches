#!/usr/bin/env bash
# Launch of a Heroic sideload game (RE4 by default, DX12) via proton-cachyos on the
# published, the last-built, or the packaged turnip.
#
# The game is not registered in Steam, the prefix was created by Heroic (sideload), so
# the launch goes directly via proton from /usr/share/steam/compatibilitytools.d.
#
#   scripts/run-game.sh [release|patched|stock|icd] [sec]
#     release  the newest out/p<level>/freedreno_icd.hostout.json (scripts/build-line.sh)
#     patched  build/out — whatever scripts/build-turnip.sh built last, which is not the
#              same library as a release and can be several levels older
#     stock    the packaged driver in /usr/lib64
#     icd      ICD=/path/to/freedreno_icd.json, for A/B series
#
# With no arguments in a terminal the script asks for the game, the driver (naming the
# sha256 and date of each .so, so a stale build/out is visible before the run rather than
# after), the run length and the HUD. A/B series pass the arguments, so nothing is asked
# and no round can drift into another game or driver.
#
# The second argument is the run length; `0`, `none` or `off` runs with no timer at all,
# for playing rather than measuring. Then the way to stop is the game's own quit or Ctrl-C
# on this script, and the cleanup at the end is what keeps re4.exe and wineserver from
# surviving into the next run.
#
# TAG=trace sets the log suffix (game-patched-trace.log): without it every
# run overwrites the previous one, while logs of different runs are needed at once.
#
# GAMEARGS="..." — extra arguments to the game. Needed to change the API:
# the RE4 engine picks it with the via.render.RenderDeviceAPI key, values —
# DirectX11 / DirectX12 / OpenGL / Vulkan (strings in re4.exe). The API after
# launch is read from [Render] Capability in local_config.ini, where the game
# writes the actually selected one — you cannot tell by eye.
#
# The driver is slipped to the loader via VK_DRIVER_FILES: /usr must not be touched,
# sudo requires a password (docs/analysis.md, section 7).
set -euo pipefail

MODE="${1:-}"
RUN_LEN="${2:-}"

# Which game to launch: GAME=<name>, or, from a terminal, a menu.
#
# Teardown is in the table because RE4 stopped being being a usable comparison vehicle: its
# menu runs at the top devfreq bin (available_frequencies 220..680, so 680 is the
# maximum rather than a clamp, and the median sits on that ceiling), its intro and load
# screens contribute frames of 0.3-4 s, and during a run RAM reaches 5.8-6.7 GiB of 7.3
# with 2.8-3.7 GiB swapped, so much of the tail belongs to the system and not to the
# driver (docs/archive/plan-next-checks.md, "what to measure on after RE4"). The installed build
# has no benchmark mode - the string "benchmark" does not occur in teardown.exe - so the
# deterministic window is the menu camera, which pans by itself and needs no input.
# Teardown is DX12-only (D3D12/, amd_ags_x64.dll), i.e. the same vkd3d-proton path as RE4.
#
# Teardown trap (2026-12-28): the game rewrites its own options.xml
# (pfx/drive_c/users/steamuser/AppData/Local/Teardown/options.xml) on every exit,
# including a D3D12 adapter probe result.  Under memory pressure the probe fails
# ("Failed to found any suitable GPU adapter" in the game's log.txt) and the file is
# saved with d3d12support=0 gfxapi=0; every later launch then runs the OpenGL path on
# the *system* Mesa (VK_DRIVER_FILES does not apply to GL), renders nothing and burns
# the run in a C0000005 storm while the proton log still shows a healthy vkd3d init.
# Repair: set both values back to 1, or the series measures a crashed GL session.
# The game's own log is pfx/.../AppData/Local/Teardown/log.txt ("Graphics API:" line).
#
#   GAME=teardown scripts/run-game.sh icd 150   # Teardown on an explicit driver
#
# The table is what the menu is built from, so a game is offered only if it can actually be
# launched: it needs a Heroic prefix, which is where the wine prefix, the C: mapping and the
# dxgi/vkd3d overrides live. Games installed on the drive without one (GodOfWar, MiSide) are
# not offered — the script would build a prefix as a side effect and the run would match
# nothing. The two directories per game are the current exFAT label (/run/media/armada/Slim)
# and the older one (Z Slim) that earlier logs use; both are accepted so a series does not
# run against a stale path after a remount. wtno is here as well as in scripts/run-wtno.sh,
# which stays the reference for its own HUD handling.
GAMES="re4 teardown avowed starfield wtno"

game_row() {
    # exe | prefix | steam app id | install dir | install dir on the old mount label
    case "$1" in
        re4)       echo "re4.exe|/var/home/armada/Games/Heroic/Prefixes/re4|2050650|/run/media/armada/Slim/Games/Resident.Evil.4.Gold.Edition-InsaneRamZes|/run/media/armada/Z Slim/Games/Resident.Evil.4.Gold.Edition-InsaneRamZes" ;;
        teardown)  echo "teardown.exe|/var/home/armada/Games/Heroic/Prefixes/teardown1167630|1167630|/run/media/armada/Slim/Games/Teardown (2022)/Teardown|/run/media/armada/Z Slim/Games/Teardown (2022)/Teardown" ;;
        avowed)    echo "Avowed.exe|/var/home/armada/Games/Heroic/Prefixes/avowed1553700|1553700|/run/media/armada/Slim/Games/Avowed.Premium.Edition-InsaneRamZes|" ;;
        starfield) echo "Starfield.exe|/var/home/armada/Games/Heroic/Prefixes/starfield1716740|1716740|/run/media/armada/Slim/Games/Starfield.Digital.Premium.Edition-InsaneRamZes|" ;;
        wtno)      echo "WolfNewOrder_x64.exe|/var/home/armada/Games/Heroic/Prefixes/wtno2014|214870|/run/media/armada/Slim/Games/Wolfenstein The New Order|/run/media/armada/Z Slim/Games/Wolfenstein The New Order" ;;
        *)         return 1 ;;
    esac
}

game_dir() {
    # The install directory that holds the exe; the first candidate otherwise, so the
    # error message names a path a reader recognises instead of nothing.
    local row exe dir first
    row="$(game_row "$1")" || return 1
    IFS='|' read -r exe _ _ dir first <<< "$row"
    local cand
    for cand in "$dir" "$first"; do
        [ -n "$cand" ] && [ -f "$cand/$exe" ] && { printf '%s\n' "$cand"; return 0; }
    done
    printf '%s\n' "$dir"
}

ask_game() {
    local name row exe n=1 answer
    declare -a by_number=()
    echo "which game? (Enter = re4)" >&2
    for name in $GAMES; do
        row="$(game_row "$name")"
        IFS='|' read -r exe _ _ _ _ <<< "$row"
        if [ -f "$(game_dir "$name")/$exe" ]; then
            printf '  %d) %-10s %s\n' "$n" "$name" "$exe" >&2
        else
            printf '  %d) %-10s %s — not found, is the drive mounted?\n' "$n" "$name" "$exe" >&2
        fi
        by_number[$n]="$name"
        n=$((n + 1))
    done
    read -r -p "> " answer
    if [ -z "$answer" ]; then
        echo re4
    elif [ -n "${by_number[$answer]:-}" ]; then
        echo "${by_number[$answer]}"
    elif game_row "$answer" >/dev/null; then
        echo "$answer"
    else
        echo "no such choice: $answer" >&2
        exit 1
    fi
}

GAME="${GAME:-$(ask_game)}"
row="$(game_row "$GAME")" || { echo "unknown GAME=$GAME (known: $GAMES)" >&2; exit 1; }
IFS='|' read -r GAME_EXE_NAME PREFIX APP_ID GAME_DIR ALT_DIR <<< "$row"
GAME_DIR="$(game_dir "$GAME")"
GAME_EXE="$GAME_DIR/$GAME_EXE_NAME"
[ -f "$GAME_EXE" ] || { echo "no game at $GAME_EXE" >&2; exit 1; }
PROTON="/usr/share/steam/compatibilitytools.d/proton-cachyos-11.0-arm64/proton"

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PATCHED_ICD="$REPO/../build/out/freedreno_icd.json"
OUT_ROOT="$REPO/../out"

# The newest release artefact built by scripts/build-line.sh: out/p<level>/, the highest
# number, ignoring the -rebuild and -a/-b staging directories. Named in the menu because
# `patched` means build/out, and build/out holds whatever scripts/build-turnip.sh produced
# last - it was the p61 library (a4bf28990f8d) while p71 was published, which is exactly the
# kind of thing a menu should say out loud rather than let a run find out.
release_icd() {
    local best=-1 level path newest=""
    for path in "$OUT_ROOT"/p[0-9]*/freedreno_icd.hostout.json; do
        [ -r "$path" ] || continue
        level="$(basename "$(dirname "$path")")"
        level="${level#p}"
        case "$level" in '' | *[!0-9]*) continue ;; esac
        if [ "$level" -gt "$best" ]; then best="$level"; newest="$path"; fi
    done
    printf '%s\n' "$newest"
}

icd_so_of() {
    # The library an ICD json names, read with python because this host has no jq.
    python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["ICD"]["library_path"])' "$1" 2>/dev/null
}

so_tag() {
    # "7827334bf36a, 08.12 12:31" for a library path: enough to tell one build from another.
    local so="$1"
    [ -r "$so" ] || { printf '%s\n' "missing"; return; }
    printf '%s, %s\n' "$(sha256sum "$so" | cut -c1-12)" "$(date -r "$so" '+%d.%m %H:%M')"
}

ask_mode() {
    local rel rel_so
    rel="$(release_icd)"
    rel_so=""
    [ -n "$rel" ] && rel_so="$(so_tag "$(icd_so_of "$rel")")"
    echo "which driver? (Enter = patched)" >&2
    if [ -n "$rel" ]; then
        printf '  1) release   %s\n' "$(basename "$(dirname "$rel")") — .so $rel_so" >&2
    else
        printf '  1) release   none under %s\n' "$OUT_ROOT" >&2
    fi
    printf '  2) patched   build/out — .so %s\n' "$(so_tag "$(icd_so_of "$PATCHED_ICD")")" >&2
    printf '  3) stock     the packaged driver in /usr/lib64\n' >&2
    read -r -p "> " answer
    case "$answer" in
        1) [ -n "$rel" ] || { echo "no release artefact to run" >&2; exit 1; }; echo release ;;
        2 | '') echo patched ;;
        3) echo stock ;;
        *) echo "no such choice: $answer" >&2; exit 1 ;;
    esac
}

MODE="${MODE:-$(ask_mode)}"

case "$MODE" in
  release)
    icd="$(release_icd)"
    [ -n "$icd" ] && [ -r "$icd" ] || { echo "no out/p<level>/freedreno_icd.hostout.json under $OUT_ROOT" >&2; exit 1; }
    export VK_DRIVER_FILES="$icd"
    ;;
  patched)
    [ -r "$PATCHED_ICD" ] || { echo "no $PATCHED_ICD — build it: scripts/build-turnip.sh" >&2; exit 1; }
    export VK_DRIVER_FILES="$PATCHED_ICD"
    ;;
  stock)
    unset VK_DRIVER_FILES || true
    ;;
  icd)
    [ -n "${ICD:-}" ] || { echo "ICD=/path/to/freedreno_icd.json is required for icd mode" >&2; exit 1; }
    [ -r "$ICD" ] || { echo "no ICD $ICD" >&2; exit 1; }
    export VK_DRIVER_FILES="$ICD"
    ;;
  *) echo "usage: $0 [release|stock|patched|icd] [timeout-sec]" >&2; exit 1 ;;
esac

# Run length: the second argument, or a question in a terminal, or 180 s. A measuring series
# always passes it, so this only changes what happens when a person runs the script by hand.
#
# NO_TIMER_ASKED records who chose the run length, which is the only thing that can tell
# "playing" from "a script forgot its timer" later.
NO_TIMER_ASKED=0
if [ -n "$RUN_LEN" ]; then
    TIMEOUT="$RUN_LEN"
elif [ -t 0 ]; then
    read -r -p "run length in seconds [180], 0 = no timer: " TIMEOUT
    TIMEOUT="${TIMEOUT:-180}"
    NO_TIMER_ASKED=1
else
    TIMEOUT=180
fi
# No timer is a mode, not a very large number: `timeout` with a huge value still puts a
# wall in the process table, and a run meant for playing has no deadline to enforce.
case "$TIMEOUT" in
    0 | none | off | no) NO_TIMER=1 ;;
    *) NO_TIMER=0 ;;
esac

# A run with no timer is for a person sitting at the screen, and only for that. Left running, it
# holds the GPU (one workload at a time is a measurement rule here, not a preference), about
# 6 GiB of the 7.3 GiB this board has, and it blocks every later round until someone notices:
# RE4 was left like this on 2026-12-08 and half an hour of the session went on it. So a run length
# that arrived as an argument or from a non-terminal caller has to be a number; the way to ask for
# no timer from a script is to say so out loud with NO_TIMER_OK=1.
if [ "$NO_TIMER" = 1 ] && [ "$NO_TIMER_ASKED" = 0 ] && [ "${NO_TIMER_OK:-0}" != 1 ]; then
    echo "refusing to run '$GAME' with no timer: a run nobody is watching holds the GPU and ~6 GiB." >&2
    echo "Pass a number of seconds, or type the 0 at a terminal, or set NO_TIMER_OK=1 if a script" >&2
    echo "really means to launch the game until it exits." >&2
    exit 2
fi

# DRIRC_CONFIGDIR is no longer set anywhere: the driver is built with --prefix=/usr and
# reads /usr/share/drirc.d itself (docs/analysis.md 10.4). unset, rather than "do
# nothing", — so that a stray variable in the caller's environment cannot swap
# driconf and make the run look successful for the wrong reason.
#
# DRIRC_TEST — the only exception, and only for experiments: a directory with
# a modified driconf. Needed to measure the cost of individual turnip options —
# in particular tu_enable_softfloat32, which is not in any env override of the
# driver and so cannot be disabled otherwise (docs/analysis.md 11.1b). The name is
# separate from DRIRC_CONFIGDIR so that the "experimental" path cannot be set by a
# normal variable without noticing it.
unset DRIRC_CONFIGDIR
if [ -n "${DRIRC_TEST:-}" ]; then
    [ -d "$DRIRC_TEST" ] || { echo "no directory $DRIRC_TEST" >&2; exit 1; }
    export DRIRC_CONFIGDIR="$DRIRC_TEST"
fi

[ -x "$PROTON" ] || { echo "no proton: $PROTON" >&2; exit 1; }
[ -f "$GAME_EXE" ] || { echo "no game: $GAME_EXE" >&2; exit 1; }
[ -d "$PREFIX" ]  || { echo "no prefix: $PREFIX" >&2; exit 1; }

# The full run log (raw) — into results/raw, it is in .gitignore: there are thousands of
# lines of wine/FEX noise that say nothing about the cause. What goes into git is the
# filtered results/game-<mode>.log, assembled by scripts/curate-game-log.sh.
mkdir -p "$REPO/results/raw"
SUFFIX="${TAG:+-$TAG}"
# RE4 keeps the historical file names (results/game-<mode>.log is referenced by the docs);
# any other game gets its own name so a Teardown run cannot overwrite RE4 evidence.
GAME_TAG=
[ "$GAME" = "re4" ] || GAME_TAG="-$GAME"
RAW="$REPO/results/raw/game${GAME_TAG}-$MODE$SUFFIX.log"
LOG="$REPO/results/game${GAME_TAG}-$MODE$SUFFIX.log"
CURATE="$REPO/scripts/curate-game-log.sh"

export STEAM_COMPAT_DATA_PATH="$PREFIX"
# proton requires a path to the steam client (proton:991) — otherwise KeyError at setup_prefix.
export STEAM_COMPAT_CLIENT_INSTALL_PATH="/var/home/armada/.local/share/Steam"
# The AppID is needed by protonfixes: without it the game fixes are not applied
# ("UNKNOWN (4)"). It only selects the fixes; the prefix is the one from the table above.
export STEAM_COMPAT_APP_ID="$APP_ID"
export PROTON_LOG=1          # /tmp/proton-$USER/*.log
export WINEDEBUG=-all
# DXVK for DX12 in proton is the standard path (dxgi DXVK + d3d12 vkd3d-proton), it
# does not need to be disabled. DLL edits in the prefix are useless: proton restores
# them from default_pfx on every launch. We catch the vkCreateInstance rejection at the
# loader level; for the full picture on ICD: VK_LOADER_DEBUG=all scripts/run-game.sh
export VK_LOADER_DEBUG="${VK_LOADER_DEBUG:-error,warn}"

# MangoHud — a Vulkan layer, not DXVK, so it works on the vkd3d DX12 path too.
# DXVK_HUD is useless here: RE4 goes through d3d12 = vkd3d-proton, DXVK does not take
# part in this path. The layer is enabled implicitly (implicit_layer.d), activated by
# the MANGOHUD=1 variable — off by default, as it should be.
#
#   HUD=1    overlay on screen
#   HUDLOG=N overlay + CSV in $HUD_DIR: N seconds of log.
#            Needed because FPS cannot be counted off the screen, and for comparing
#            runs numbers are needed, not a picture.
#
# HUDINTERVAL — sample period in ms, default 1000 (once per second).
# Historically it was hard-coded to 1000, and that is not enough: over a 150 s run
# n≈85 samples, and the p50 spread between runs that are known to be equivalent
# reaches 24–43 ms (docs/analysis.md, section 15 and results/fps-patched-*.csv).
# On such noise an effect below ~40% cannot be separated in principle, so
# for frametime comparisons set 100 (n≈1500). For earlier series
# behavior does not change — the default value is the same.
#
# MangoHud logs go to /tmp (tmpfs) on purpose: the game folder is exFAT, and a CSV of
# several hundred lines per run — on exFAT that is extra writes.
HUD_DIR=/tmp/opencode/mangologs

# In a terminal, ask; a measuring series sets HUD or HUDLOG itself and a run with no
# terminal has nobody to answer, so the default stays off.
if [ -t 0 ] && [ -z "${HUD:-}" ] && [ -z "${HUDLOG:-}" ]; then
    read -r -p "MangoHud: Enter = off, y = overlay, N = overlay plus N seconds of CSV: " hud_answer
    case "$hud_answer" in
        '' | n | N | no) : ;;
        y | Y | yes) HUD=1 ;;
        *)
            case "$hud_answer" in
                *[0-9]*) HUDLOG="$hud_answer" ;;
                *) echo "ignoring '$hud_answer': not y and not a number of seconds" ;;
            esac
            ;;
    esac
fi

if [ -n "${HUDLOG:-}" ]; then
    rm -rf "$HUD_DIR"
    mkdir -p "$HUD_DIR"
    export MANGOHUD=1
    export MANGOHUD_CONFIG="autostart_log,log_interval=${HUDINTERVAL:-1000},log_duration=${HUDLOG},output_folder=${HUD_DIR},ram,vram"
elif [ -n "${HUD:-}" ]; then
    export MANGOHUD=1
fi

echo "=== $MODE ==="
echo "game:   $GAME_EXE"
echo "prefix: $PREFIX"
echo "driver: ${VK_DRIVER_FILES:-stock /usr/lib64}"
echo "log:    $LOG  (full: $RAW)"
echo

# Which .so exactly gets loaded — recorded in the log, otherwise a run
# cannot be told apart from a silent rollback to the packaged driver.
#
# On stock there are TWO devices visible (Adreno + llvmpipe), so there are two
# sparseResidencyImage2D lines too — they must be labeled, otherwise it is unclear
# which one matters. With VK_DRIVER_FILES there is one device.
{
  echo "# date: $(date -Is)"
  echo "# VK_DRIVER_FILES=${VK_DRIVER_FILES:-<unset>}"
  echo "# DRIRC_CONFIGDIR=${DRIRC_CONFIGDIR:-<unset>}"
  echo "# MANGOHUD=${MANGOHUD:-<unset>}"
  echo "# MANGOHUD_CONFIG=${MANGOHUD_CONFIG:-<unset>}"
  echo "# devices (name | sparseResidencyImage2D):"
  vulkaninfo 2>/dev/null | awk '
    /deviceName/ { dev=$3" "$4" "$5" "$6" "$7 }
    /sparseResidencyImage2D/ { print "#   " dev " | " $3; dev="" }
  '
  echo "# ---"
} > "$RAW"

rm -f /tmp/proton-"${USER:-armada}"/*.log 2>/dev/null || true

# CWD must be the game folder: RE4 looks for re_chunk_000.pak and local_config.ini
# relative to the current directory, otherwise it writes an empty config in the wrong place.
cd "$GAME_DIR"

set +e
# ${EXTRA[@]+...} — array expansion compatible with set -u when empty.
read -r -a EXTRA <<< "${GAMEARGS:-}"
if [ "$NO_TIMER" = 1 ]; then
    echo "run length: no timer — the game runs until it exits"
    "$PROTON" waitforexitandrun "$GAME_EXE" ${EXTRA[@]+"${EXTRA[@]}"} >>"$RAW" 2>&1
else
    echo "run length: ${TIMEOUT}s, then SIGINT"
    timeout --foreground --signal=INT "$TIMEOUT" \
        "$PROTON" waitforexitandrun "$GAME_EXE" ${EXTRA[@]+"${EXTRA[@]}"} >>"$RAW" 2>&1
fi
RC=$?
set -e

# timeout kills proton but not the game: re4.exe and wineserver survive SIGINT and
# stay alive. The next run then starts on top of them, into the same wineserver,
# and two sets of d3d12_device_create show up in the log — run numbers get mixed.
# So after a timeout we clean up the processes and say so explicitly.
#
# The pattern has to exclude our own tooling: the sampler runs with `--match re4.exe`, so its own
# command line contains the pattern, and a plain `pkill -f 're4\.exe'` killed the series sampler at
# the end of the first round (measured 2026-12-03: system.csv covered 101 s of a 926 s series, so
# seven rounds had no memory/clock sidecar at all).
kill_matching() {
    local pattern="$1" sig="$2" pid cmd
    for pid in $(pgrep -f "$pattern" 2>/dev/null || true); do
        [ "$pid" = "$$" ] && continue
        cmd="$(tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null || true)"
        case "$cmd" in
            *stall-cause-sampler*|*run-game*|*with-agent-off*|*agent-off-runner*) continue ;;
        esac
        [ -n "$cmd" ] || continue          # zombies and kernel threads: nothing to signal
        kill "-$sig" "$pid" 2>/dev/null || true
    done
}

LEFTOVER="$(pgrep -f 're4\.exe' 2>/dev/null || true)"
if [ -n "$LEFTOVER" ]; then
    echo "re4.exe is still running (pid $LEFTOVER) — killing it, otherwise the next run"
    echo "will start on top of it and the logs will mix"
    kill_matching 're4\.exe' TERM
    sleep 2
    kill_matching 'wineserver' TERM
    sleep 1
    pgrep -f 're4\.exe' >/dev/null 2>&1 && kill_matching 're4\.exe' KILL || true
fi

echo
echo "exit code: $RC"
echo -n "API from local_config.ini: "
grep -m1 '^Capability=' "$GAME_DIR/local_config.ini" 2>/dev/null || echo "(no key)"

# Full log -> filtered (results/game-<mode>.log).
"$CURATE" "$RAW" "$LOG"

# Copy of the proton log (PROTON_LOG=1) — into raw: for some launches it is not created,
# so only existing ones are copied.
for f in /tmp/proton-"${USER:-armada}"/*.log; do
  [ -e "$f" ] && cp "$f" "$REPO/results/raw/proton-$MODE$SUFFIX-$(basename "$f")"
done

exit $RC
