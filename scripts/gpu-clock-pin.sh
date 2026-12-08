#!/bin/bash
# Pin the a740 to its top GPU frequency for a measurement, and put it back.
#
# Why this exists.  The devfreq governor (simple_ondemand, 50 us polling, 220-680 MHz on this
# board) can hold one run of identical source at 475 MHz and the next at 680 MHz, which is up to
# 1.4x gpu_ns for the same commands.  docs/a740-code-audit-2026-12-01.md 12.6 records the
# mechanism as unidentified and scripts/clock-attribution.py measures it; scripts/gpu-clock-wrap.py
# only reports the state after the fact, so an A/B has to throw away mismatched rounds and hope
# enough survive.  Reporting cannot fix a bias that points the same way in every round: on
# results/raw/rp-bench/gate0074-* the low-clock round landed on the baseline side more often than
# not, which is a manufactured win for the candidate.
#
# The pinning interface is group-writable here:
#
#   $ ls -l /sys/class/devfreq/3d00000.gpu/min_freq
#   -rw-rw-r-- 1 root wheel 4096 ... /sys/class/devfreq/3d00000.gpu/min_freq
#
# and the measuring user is in `wheel`, so no root is needed - contrary to what the earlier note
# assumed.  Writing min_freq = max_freq = 680000000 leaves the governor in place but removes the
# low states, so the workload still runs through the driver's normal ramp, it just cannot be
# served at 220 MHz.
#
# Two things to know before using it:
#
#  - It is a host-wide state change, not a per-process one: anything else using the GPU while it
#    is pinned is served at top clock too, and the board draws more power and runs hotter.  A
#    thermal throttle would show up as below_top_pct > 0 in gpu-clock-wrap output, so keep reading
#    that line even with the pin on.
#  - It is not the shipping condition.  The pin removes one source of variance so a small driver
#    effect can be seen; whether the effect survives on a governor that idles the GPU down is a
#    separate question, and a win that only exists at a pinned clock has to be reported that way.
#
# Usage:
#   scripts/gpu-clock-pin.sh on      # save the current min_freq, pin to max_freq
#   scripts/gpu-clock-pin.sh off     # restore the saved min_freq
#   scripts/gpu-clock-pin.sh status  # what the kernel is set to now
#
# Every `on` must be paired with an `off`.  The previous value is kept in
# ${TMPDIR:-/tmp/opencode}/gpu-clock-pin.state, and `on` refuses to overwrite a saved value it did
# not write, so a nested `on` cannot lose the original.
set -euo pipefail

dev="${DEVFREQ_DIR:-/sys/class/devfreq/3d00000.gpu}"
state="${STATE:-${TMPDIR:-/tmp/opencode}/gpu-clock-pin.state}"

status() {
    printf 'min=%s max=%s cur=%s governor=%s state=%s\n' \
        "$(cat "$dev/min_freq")" "$(cat "$dev/max_freq")" "$(cat "$dev/cur_freq")" \
        "$(cat "$dev/governor")" "$([[ -f $state ]] && cat "$state" || echo none)"
}

write() {  # file value
    echo "$2" > "$dev/$1" || { echo "write to $dev/$1 failed (group wheel?)" >&2; exit 1; }
}

case "${1:-status}" in
    on)
        if [[ -f "$state" ]]; then
            echo "already pinned: $state holds $(cat "$state"); run 'off' first" >&2
            exit 1
        fi
        max=$(cat "$dev/max_freq")
        cur=$(cat "$dev/min_freq")
        echo "$cur" > "$state"
        write min_freq "$max"
        echo "pinned: min_freq $cur -> $max (was saved to $state)"
        status
        ;;
    off)
        if [[ ! -f "$state" ]]; then
            echo "no saved state at $state; leaving min_freq as it is" >&2
            status
            exit 0
        fi
        saved=$(cat "$state")
        write min_freq "$saved"
        rm -f "$state"
        echo "restored: min_freq -> $saved"
        status
        ;;
    status)
        status
        ;;
    *)
        echo "usage: $0 on|off|status" >&2
        exit 2
        ;;
esac
