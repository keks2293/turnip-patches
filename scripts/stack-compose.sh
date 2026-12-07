#!/bin/bash
# Compose one of the three build paths into an ordered patch list.
#
#   scripts/stack-compose.sh <ours|armada|android> [-o <file>]
#
# The list is patches/RELEASE-STACK.txt (the release set, in ship-line order) followed by
# patches/stacks/extras/<variant>.txt.  Nothing here repeats the release set on purpose:
# patches/stacks/android-both.txt carried its own copy of the list and drifted from the
# release set by five files (0066 and the four multi-region hoists) without anyone noticing,
# which is the failure this script removes.  A per-release snapshot in patches/stacks/ is the
# one place a full copy is still correct, because a snapshot is supposed to stop moving.
#
# The output is what scripts/build-line.sh applies and what make-release.sh --stack accepts:
#
#   scripts/stack-compose.sh android -o /tmp/opencode/android.stack
#   scripts/build-turnip-android.sh /tmp/opencode/android.stack p68
#
# Entries are patches/-relative, so a variant file names its directory (android/0902-...patch).
# Comments and blank lines are dropped; the order of the extras file is kept.
set -euo pipefail

die() { echo "stack-compose: $*" >&2; exit 1; }

[[ $# -ge 1 ]] || die "usage: stack-compose.sh <ours|armada|android> [-o file]"
variant="$1"; shift
out=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        -o) [[ $# -ge 2 ]] || die "-o needs a file"; out="$2"; shift 2 ;;
        *) die "unknown option $1" ;;
    esac
done

repo="$(cd "$(dirname "$0")/.." && pwd)"
release="$repo/patches/RELEASE-STACK.txt"
extra="$repo/patches/stacks/extras/${variant}.txt"

[[ -f "$release" ]] || die "no release set at $release"
[[ -f "$extra" ]] || die "no path '$variant': expected one of $(cd "$repo/patches/stacks/extras" && ls *.txt | tr '\n' ' ')"

emit() {
    grep '\.patch$' "$release"
    grep '\.patch$' "$extra" || true
}

if [[ -n "$out" ]]; then
    mkdir -p "$(dirname "$out")"
    emit > "$out"
    echo "stack-compose: $variant -> $out ($(wc -l < "$out") entries)"
else
    emit
fi
