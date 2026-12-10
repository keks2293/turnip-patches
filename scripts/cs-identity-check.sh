#!/usr/bin/env bash
# Byte identity of the command stream between two driver builds.
#
# A patch that claims "layout only, no decision changes" has to show it in the packets, not
# argue it.  Dumps are taken with the driver's own RD dumper (FD_RD_DUMP) from the renderpass
# vehicle, and compared file by file.
#
#   BASE_ICD=../out/p76-line2/freedreno_icd.hostout.json \
#   CAND_ICD=../out/cand-0085/freedreno_icd.hostout.json \
#     scripts/cs-identity-check.sh
#
# Env: RP_BIN, SHAPES (default "0 2 5"), RP_W/RP_H (default 1920x1080), RP_CYCLES (default 6),
# RP_EXTRA (extra env for the vehicle, e.g. "RP_DRAWS=16"), OUTDIR (default /tmp/opencode/cs-id).
#
# Note: .rd dumps are gzip-compressed.  Comparing hashes on the compressed file is fine; a byte
# diff must decompress first, or the whole file "differs" from a compression artifact.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
base="${BASE_ICD:?BASE_ICD=<path to freedreno_icd json>}"
cand="${CAND_ICD:?CAND_ICD=<path to freedreno_icd json>}"
bin="${RP_BIN:-$repo/../build/a740-rp-bench}"
shapes="${SHAPES:-0 2 5}"
w="${RP_W:-1920}"
h="${RP_H:-1080}"
cycles="${RP_CYCLES:-6}"
work="${OUTDIR:-/tmp/opencode/cs-id}"

[[ -x "$bin" ]] || { echo "vehicle missing: $bin" >&2; exit 1; }
[[ -f "$base" && -f "$cand" ]] || { echo "arm ICD missing" >&2; exit 1; }

dump() { # icd tag shape -> dumps in $work/$tag-s$shape
    local icd="$1" tag="$2" shape="$3"
    rm -rf "$work/$tag-s$shape"
    mkdir -p "$work/$tag-s$shape"
    env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
        VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
        FD_RD_DUMP=enable FD_RD_DUMP_PATH="$work/$tag-s$shape" \
        RP_SHAPE="$shape" RP_W="$w" RP_H="$h" RP_CYCLES="$cycles" \
        ${RP_EXTRA:+$RP_EXTRA} \
        "$bin" > "$work/$tag-s$shape.stdout" 2>&1
    ls "$work/$tag-s$shape"/*.rd | sort
}

fail=0
for shape in $shapes; do
    mapfile -t b < <(dump "$base" base "$shape")
    mapfile -t c < <(dump "$cand" cand "$shape")
    if (( ${#b[@]} != ${#c[@]} )); then
        echo "shape $shape: DIFFERENT submit count ${#b[@]} vs ${#c[@]}"
        fail=1
        continue
    fi
    same=0
    diffs=()
    for i in "${!b[@]}"; do
        if cmp -s "${b[$i]}" "${c[$i]}"; then
            same=$((same + 1))
        else
            diffs+=("${b[$i]##*/}")
        fi
    done
    echo "shape $shape, ${w}x${h}: $same/${#b[@]} dumps byte-identical${diffs:+, differing: ${diffs[*]}}"
    for name in ${diffs[@]+"${diffs[@]}"}; do
        python3 - "$(dirname "${b[0]}")/${name}" "$(dirname "${c[0]}")/${name}" <<'PY'
import gzip, sys
a = gzip.decompress(open(sys.argv[1], 'rb').read())
b = gzip.decompress(open(sys.argv[2], 'rb').read())
if len(a) != len(b):
    print("   %s: decompressed sizes differ %d vs %d" % (sys.argv[1].split('/')[-1], len(a), len(b)))
    sys.exit(0)
runs, prev, start = [], None, None
for i, (x, y) in enumerate(zip(a, b)):
    if x != y:
        if prev is None:
            start = i
        prev = i
    elif prev is not None:
        runs.append((start, prev))
        prev = None
if prev is not None:
    runs.append((start, prev))
nd = sum(e - s + 1 for s, e in runs)
print("   %s: equal length %d, %d differing bytes in %d runs, first at %d"
      % (sys.argv[1].split('/')[-1], len(a), nd, len(runs), runs[0][0] if runs else -1))
PY
        fail=1
    done
done
exit $fail
