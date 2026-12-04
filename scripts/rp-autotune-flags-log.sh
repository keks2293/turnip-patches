#!/bin/bash
# Regenerate results/rp-autotune-flags.log: which modifier set each spelling of
# TU_AUTOTUNE_FLAGS gives each of the two default builds.  The builds are the shipped
# default (0056 + 0057 + 0058 + 0059 + 0060) and the default it replaced (0058), because
# the thing under test is what a name does to the default set, and that set changed.
set -euo pipefail
cd "$(dirname "$0")/.."
out=${OUT:-results/rp-autotune-flags.log}

NEW_BUILD=out/small-rp-decide-default
OLD_BUILD=out/rmw-coalesce-default

{
    cat <<'EOF'
TU_AUTOTUNE_FLAGS: what each spelling resolves to, on the default build and the one it replaced
================================================================================================

Why this gate exists.  Since 0056 the variable *edits* `get_default_mod_flags()` instead of
replacing it, so the question is not only "does `small_rp_decide` set its bit" but "does
naming one modifier keep the defaults" - a case that silently loses a default is a bug no
perf number would show.  The default has grown with the mode family: GMEM_TILE_REPLAY (0056),
plus GMEM_RMW_COALESCE (0058), plus SMALL_RP_DECIDE (0060), so the same thirteen cases are
worth running against each build whose default differs.  Read the columns as: the modifier
names the driver reports for itself at startup (`TU_DEBUG=startup` -> `TU_AUTOTUNE:
Algorithm: ..., Mod Flags: 0x<n> (<names>)`; the mask is printed in decimal after `0x`, a
pre-existing quirk of `to_string`, while the name list is generated from the same bits by
`MODF_STR`, so the names are what to assert on), plus the warning a name it does not know
produces.  `<none>` is the empty set, i.e. mask 0.

Builds:
  out/small-rp-decide-default 349753b35245529d181275b2aa6d1845c9d7c6037f4439c15f451889cedee8ed
                              default GMEM_TILE_REPLAY | GMEM_RMW_COALESCE | SMALL_RP_DECIDE = 0x70
  out/rmw-coalesce-default    030a066ef6e286bc19fcf9f5e8ba86e3fdf2b793132f10e4946d337bca622e65
                              default GMEM_TILE_REPLAY | GMEM_RMW_COALESCE = 0x30

Reproduce:
  ICD=$PWD/out/small-rp-decide-default/freedreno_icd.hostout.json scripts/rp-autotune-flags-gate.sh
  ICD=$PWD/out/rmw-coalesce-default/freedreno_icd.hostout.json    scripts/rp-autotune-flags-gate.sh

1. The build that ships (0056 + 0057 + 0058 + 0059 + 0060)

EOF
    ICD="$PWD/$NEW_BUILD/freedreno_icd.hostout.json" scripts/rp-autotune-flags-gate.sh

    cat <<'EOF'

   Read against the default of 0x70: `unset`, `tile_replay`, `rmw_coalesce` and
   `small_rp_decide` each keep the whole set of three - naming a modifier that is already on
   changes nothing - and each of the three negative spellings takes exactly its own modifier
   out and leaves the other two.  `tune_small` adds to the three instead of replacing them
   (the additivity 0056 added), `tune_small,no_rmw_coalesce` and
   `tune_small,no_small_rp_decide` show the halves compose in both directions,
   `big_gmem,rmw_coalesce` adds one and keeps the rest, `none` is the empty set, `all` is the
   five names this GPU supports, and an unknown name warns and keeps the default rather than
   clearing it.

   One pair is worth reading twice.  `no_small_rp_decide` prints
   `GMEM_TILE_REPLAY GMEM_RMW_COALESCE`, which is the default of the build below: the way
   back for the newest default is exactly the previous default, not a fourth state.

2. The default it replaced (0058), the same thirteen cases

EOF
    ICD="$PWD/$OLD_BUILD/freedreno_icd.hostout.json" scripts/rp-autotune-flags-gate.sh

    cat <<'EOF'

   The point of running the older build is the warnings column.  `small_rp_decide` and
   `no_small_rp_decide` are not names there at all: the parser warns and keeps
   GMEM_TILE_REPLAY GMEM_RMW_COALESCE, so configuration written against the new driver is
   inert on the old one instead of turning something else on.  And the two builds reach the
   empty set by different routes - `none` on both, `no_tile_replay` on the new build leaving
   two modifiers where the old one leaves one.

One run of two cycles per case: the autotune configuration is a device-lifetime one-shot, so
the runs only have to reach device creation.  Nothing in this log is a perf number; the
modifier semantics are in the enum at the top of `tu_autotune.cc` and the measurements behind
them in `results/rp-mode-tile-replay.log`, `results/rp-mode-rmw-rule.log` and
`results/rp-mode-small-rp.log`.
EOF
} >"$out"
echo "wrote $out ($(wc -l <"$out") lines)"
