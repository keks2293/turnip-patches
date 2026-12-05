#!/usr/bin/env bash
# Drive a TU_DEBUG A/B on a connected Android device, and prove the flag arrived.
#
# Why this is a script and not one `setprop`. Three of the four things that can go wrong on this
# path are silent, all verified in results/android-wait-tile-end-toggle.md:
#
#   1. the key has to be `debug.mesa.tu.debug`. `os_get_android_option()` prefixes `mesa.`,
#      lowercases and turns `_` into `.`, then tries `debug.` and `vendor.`, and the unprefixed
#      form only below API 33 - our build is `-Dplatform-sdk-version=36`, so two keys, not three.
#      `vendor.mesa.tu.debug` is also searched but `vendor.` is `vendor_default_prop`, which shell
#      has no `set_prop` rule for: `setprop vendor.mesa.tu.debug ...` is the one that gets denied.
#   2. a misspelled option name is dropped without a word. `parse_debug_string()`
#      (src/util/u_debug.c:449) has no else branch, so `wait_tile_edn` looks exactly like success.
#      That is why --probe exists: ask for `startup` too, and the driver prints its own mask.
#   3. the flags are read once per process, at device creation (tu_device.cc:2122 ->
#      tu_env_init(), call_once), and `wait_tile_end` is not in `tu_runtime_debug_flags`, so a
#      `setprop` without a force-stop changes nothing at all.
#   4. whether the app may read the property at all is a policy question. AOSP-derived policy has
#      `get_prop(domain, debug_prop)` (private/domain.te) and `set_prop(shell, debug_prop)`
#      (private/shell.te:181, not userdebug_or_eng), so it should work on a user build; --probe is
#      the check that this particular OEM policy agrees, before any frame time is interpreted.
#
# The mask printed by `startup` is the numeric proof: bit 0 is TU_DEBUG_STARTUP and therefore
# "the property reached this process"; the bit of the flag under test says it parsed. For Mesa
# 27.0.0-devel, TU_DEBUG_WAIT_TILE_END is bit 39 (tu_util.h:78), so `startup,wait_tile_end` must
# read back 0x8000000001. --probe tests bit 0 as the arrival test and the flag's bit as a bonus,
# because bit numbers are the thing a future Mesa can move.
#
# Usage (PKG is the game's package; without it, start the app yourself):
#   PKG=com.example.game scripts/device-tu-debug-ab.sh --probe wait_tile_end
#   PKG=com.example.game scripts/device-tu-debug-ab.sh --set  wait_tile_end
#   PKG=com.example.game scripts/device-tu-debug-ab.sh --set  ""
#   PKG=com.example.game scripts/device-tu-debug-ab.sh --latency 20
#   PKG=com.example.game scripts/device-tu-debug-ab.sh --status
#
#   DRY_RUN=1 ... prints every adb command instead of sending it.  That is how this file was
#   written and reviewed: no device is attached to the machine that authored it, so it has not
#   been exercised against hardware.  Treat the first real run as --status plus --probe.
#
# Reading frames: --latency uses SurfaceFlinger's present timestamps, which exist for a Vulkan
# swapchain too (unlike `dumpsys gfxinfo`, which only sees the system's own FrameMetrics). The
# game's own counter is still the better number when it has one.
set -uo pipefail

PROP="${PROP:-debug.mesa.tu.debug}"
PKG="${PKG:-}"
ADB="${ADB:-adb}"
SERIAL="${SERIAL:-}"
outdir="${OUTDIR:-results/raw/android-ab}"
wait_start="${WAIT_START:-30}"
dry="${DRY_RUN:-0}"

# bit numbers from src/freedreno/vulkan/tu_util.h of the Mesa this repo builds
bit_of() {
   case "$1" in
      startup) echo 0 ;;
      wait_tile_end) echo 39 ;;
      *) echo "" ;;
   esac
}

# the mask a correct build must report for "startup,<flag>": 0x8000000001 for wait_tile_end
expected() {
   local mask=1 bit
   bit="$(bit_of "$1")"
   [ -n "$bit" ] && mask=$(( mask | (1 << bit) ))
   printf "0x%x\n" "$mask"
}

adb_cmd() {
   local args=("$ADB")
   [ -n "$SERIAL" ] && args+=("-s" "$SERIAL")
   printf '  \$' >&2
   printf ' %q' "${args[@]}" "$@" >&2
   echo >&2
   [ "$dry" = "1" ] && return 0
   "${args[@]}" "$@"
}

need_device() {
   [ "$dry" = "1" ] && return 0
   local n
   n="$($ADB ${SERIAL:+-s "$SERIAL"} devices | awk 'NR>1 && $2=="device"' | wc -l)"
   if [ "$n" -lt 1 ]; then
      echo "no device: \`adb devices\` lists none. Connect the phone with USB debugging on," >&2
      echo "or set SERIAL=host:5555 after \`adb connect\`. DRY_RUN=1 prints the commands instead." >&2
      exit 1
   fi
}

force_stop() {
   if [ -n "$PKG" ]; then
      adb_cmd shell am force-stop "$PKG"
      echo "  stopped $PKG; start it again for the new flag to be read"
   else
      echo "  PKG is unset: restart the app yourself, the flags are read once per process"
   fi
}

set_flag() {
   local value="$1"
   need_device
   adb_cmd shell setprop "$PROP" "$value"
   local read
   read="$(adb_cmd shell getprop "$PROP" | tr -d '\r')"
   [ "$dry" = "1" ] && read="$value"
   if [ "$read" != "$value" ]; then
      echo "  FAILED: $PROP reads '$read', not '$value'. The write was refused or the name is" >&2
      echo "  reserved by the OEM policy; nothing below this line can be trusted." >&2
      exit 1
   fi
   echo "  $PROP = '$value' (read back from the device)"
   force_stop
}

check_mask() {
   local flag="$1" expected_bit bit mask line
   local value="startup"
   [ -n "$flag" ] && value="startup,$flag"
   expected_bit="$(bit_of "$flag")"
   echo "  asking for '$value'; waiting up to ${wait_start}s for the app to create its device"
   if [ "$dry" = "1" ]; then
      echo "  DRY_RUN: cannot read logcat, reporting the mask the flag must produce: $(expected "$flag")"
      return 0
   fi
   local deadline=$(( $(date +%s) + wait_start ))
   while [ "$(date +%s)" -lt "$deadline" ]; do
      line="$(adb_cmd shell logcat -d 2>/dev/null | grep -o 'TU_DEBUG=0x[0-9a-fA-F]*' | tail -1)"
      [ -n "$line" ] && break
      sleep 2
   done
   if [ -z "$line" ]; then
      echo "  FAILED: no TU_DEBUG=0x... line. Either the app has not started since the setprop," >&2
      echo "  or this OEM policy stops the app from reading $PROP. Do not run the A/B yet." >&2
      exit 1
   fi
   mask="${line#TU_DEBUG=}"
   echo "  driver reports $mask"
   if ! [ "$(( mask & 1 ))" = "1" ]; then
      echo "  FAILED: bit 0 (startup) is not set, so the property did not reach the driver." >&2
      exit 1
   fi
   echo "  bit 0 set: the property reached the driver in the app process"
   if [ -n "$expected_bit" ]; then
      bit="$(( 1 << expected_bit ))"
      if [ "$(( mask & bit ))" = "$bit" ]; then
         echo "  bit $expected_bit set: '$flag' parsed. The A/B is meaningful (expected $(expected "$flag"))."
      else
         echo "  FAILED: bit $expected_bit for '$flag' is not set in $mask. The name is not an" >&2
         echo "  option of this build (a wrong name is dropped silently), or the bit number moved." >&2
         exit 1
      fi
   else
      echo "  '$flag' has no bit number in this script, so only arrival is checked."
   fi
}

cmd="${1:-}"
[ -z "$cmd" ] && { sed -n '1,12p' "$0"; exit 2; }
case "$cmd" in
   --probe)
      flag="${2:-wait_tile_end}"
      set_flag "startup,$flag"
      adb_cmd shell logcat -c
      check_mask "$flag"
      echo "  now: --set '$flag' and --set '' are the two arms, and both are known to arrive"
      ;;
   --set)
      set_flag "${2:-}"
      ;;
   --clear)
      set_flag ""
      ;;
   --status)
      need_device
      echo "  $PROP = '$(adb_cmd shell getprop "$PROP" | tr -d '\r')'"
      echo "  driver on the device reports itself in the app's renderer string; the artefact's"
      echo "  identity is 'Mesa 27.0.0-devel (git-<10>)', see meta.json next to the .so"
      ;;
   --latency)
      secs="${2:-20}"
      need_device
      [ -n "$PKG" ] || { echo "PKG is required for --latency" >&2; exit 2; }
      mkdir -p "$outdir"
      layer="$(adb_cmd shell dumpsys SurfaceFlinger --list | tr -d '\r' | grep -i "$PKG" | head -1)"
      if [ "$dry" = "1" ] && [ -z "$layer" ]; then layer="$PKG/dry-run"; fi
      [ -n "$layer" ] || { echo "no SurfaceFlinger layer matches $PKG while it is not running?" >&2; exit 1; }
      echo "  layer: $layer  (present timestamps are collected for ${secs}s - play now)"
      sleep "$secs"
      arm="$(adb_cmd shell getprop "$PROP" | tr -d '\r')"
      f="$outdir/latency-$(date +%Y%m%d-%H%M%S)-${arm:-default}.txt"
      adb_cmd shell dumpsys SurfaceFlinger --latency "$layer" > "$f"
      echo "  raw: $f  (arm: '$PROP' = '$arm')"
      if [ "$dry" = "1" ]; then
         echo "  DRY_RUN: nothing captured, the summary below is skipped"
         exit 0
      fi
      # third column is the present time in ns; deltas of it are the frame intervals
      awk 'NR==1 { next } $3+0 > 0 { if (prev) { d = ($3 - prev) / 1e6; a[n++] = d } prev = $3 }
           END { if (n == 0) { print "  no presents"; exit }
                 for (i = 0; i < n; i++) for (j = i + 1; j < n; j++)
                    if (a[j] < a[i]) { t = a[i]; a[i] = a[j]; a[j] = t }
                 printf "  frames=%d  min=%.2f ms  median=%.2f ms  p95=%.2f ms  max=%.2f ms\n",
                        n, a[0], a[int(n/2)], a[int(n*0.95)], a[n-1] }' "$f"
      ;;
   *)
      echo "unknown command '$cmd' (--probe|--set|--clear|--status|--latency)" >&2
      exit 2
      ;;
esac
