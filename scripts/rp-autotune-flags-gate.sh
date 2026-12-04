#!/bin/bash
# What modifier set does each spelling of TU_AUTOTUNE_FLAGS give the driver?
#
# Prints, per case, the modifier names the driver reports for itself at startup
# (TU_DEBUG=startup -> "TU_AUTOTUNE: Algorithm: ..., Mod Flags: 0x<n> (<names>)", which
# goes through mesa_logi and so is not anchored at the line start) plus any warning it
# emits.  The default matters as much as the names: since 0056 the variable edits
# get_default_mod_flags() instead of replacing the set, so a case that silently loses a
# default is a bug, and since 0058 the default holds two modifiers
# (GMEM_TILE_REPLAY | GMEM_RMW_COALESCE).
#
#   ICD=$PWD/out/rmw-coalesce-default/freedreno_icd.hostout.json \
#     scripts/rp-autotune-flags-gate.sh
#   ICD=$PWD/out/tile-replay-default/freedreno_icd.hostout.json \
#     scripts/rp-autotune-flags-gate.sh          # the build before the credit
#
# Names rather than masks because the mask in that line is printed in decimal after "0x"
# (pre-existing quirk of to_string) while the name list is generated from the same bits by
# MODF_STR.  One short run per case: the config is a device-lifetime one-shot, so two
# cycles are enough to reach device creation.
set -uo pipefail

ICD=${ICD:?path to a freedreno_icd json of the build to inspect}
BIN=${RP_BIN:-/var/home/armada/opencode/build/a740-rp-bench4}

run() {  # $1 = value of TU_AUTOTUNE_FLAGS, or <unset> to leave it out of the environment
    local val=$1 log names warn line
    log=$(mktemp)
    if [ "$val" = "<unset>" ]; then
        env -u TU_AUTOTUNE_FLAGS VK_DRIVER_FILES="$ICD" TU_DEBUG=startup \
            RP_CYCLES=2 "$BIN" >"$log" 2>&1
    else
        VK_DRIVER_FILES="$ICD" TU_DEBUG=startup RP_CYCLES=2 \
            TU_AUTOTUNE_FLAGS="$val" "$BIN" >"$log" 2>&1
    fi
    line=$(grep -o "Mod Flags: 0x[0-9]* ([^)]*)" "$log" | head -1)
    names=${line#*(}
    names=${names%)}
    # An empty list is a result, not a missing line: `none` and `no_tile_replay` on a
    # single-default build both mean mask 0.
    if [ -z "$line" ]; then
        names="<no config line>"
    elif [ -z "$names" ]; then
        names="<none>"
    fi
    warn=$(grep -o "Unrecognized name in TU_AUTOTUNE_FLAGS='[^']*'" "$log" | head -1)
    printf '%-26s %-58s %s\n' "$val" "$names" "${warn:+warns: $warn}"
    rm -f "$log"
}

echo "icd: $ICD"
echo "case                       modifiers the driver reports"
run "<unset>"
for v in tile_replay no_tile_replay rmw_coalesce no_rmw_coalesce small_rp_decide \
         no_small_rp_decide tune_small tune_small,no_rmw_coalesce \
         tune_small,no_small_rp_decide big_gmem,rmw_coalesce none all not_a_modifier; do
    run "$v"
done
