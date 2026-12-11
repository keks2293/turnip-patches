#!/usr/bin/env bash
# RD dumps of two arms with per-arm environment, then a byte comparison of the decompressed streams
# reported as 32-bit words.  `scripts/cs-identity-check.sh` answers "are the streams identical"; this
# answers "if they are not, what changed", because a shifted allocation shows up as many word
# differences whose deltas repeat, while a packet change shows up as a different opcode and a size
# difference.
#
#   RP_SHAPE=3 RP_W=1600 RP_H=900 RP_DRAWS=8 RP_CYCLES=6 \
#   scripts/rd-dword-diff.sh ../out/p79/freedreno_icd.hostout.json \
#                           ../out/cand-0092/freedreno_icd.hostout.json \
#                           "BASE_ENV_FOR_ARM_A" "BASE_ENV_FOR_ARM_B"
#
# The two arms run in the same order with the same vehicle, so submit N of one arm is submit N of the
# other.  A word delta that repeats in every submit and equals a power of two is an address moved by
# the allocation, not a driver decision.
set -uo pipefail

bin="${RP_BIN:-$(cd "$(dirname "$0")/.." && pwd)/../build/a740-rp-bench}"
work="${OUTDIR:-/tmp/opencode/rdcmp}"
a_icd="${1:?arm A icd json}"
b_icd="${2:?arm B icd json}"
a_env="${3:-}"
b_env="${4:-}"
RP_SHAPE="${RP_SHAPE:-3}"
RP_W="${RP_W:-1600}"
RP_H="${RP_H:-900}"
RP_DRAWS="${RP_DRAWS:-8}"
RP_CYCLES="${RP_CYCLES:-6}"

[[ -x "$bin" ]] || { echo "vehicle missing: $bin" >&2; exit 1; }
rm -rf "$work"; mkdir -p "$work"

dump() { # tag icd extra_env
    local tag=$1 icd=$2 extra=$3
    mkdir -p "$work/$tag"
    env -u VK_DRIVER_FILES VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
      FD_RD_DUMP=enable FD_RD_DUMP_PATH="$work/$tag" \
      RP_SHAPE="$RP_SHAPE" RP_W="$RP_W" RP_H="$RP_H" RP_DRAWS="$RP_DRAWS" RP_CYCLES="$RP_CYCLES" \
      $extra \
      "$bin" > "$work/$tag.stdout" 2>&1
}

dump a "$a_icd" "$a_env"
dump b "$b_icd" "$b_env"

python3 - "$work" <<'PY'
import gzip, os, sys
w = sys.argv[1]
A = sorted(os.listdir(os.path.join(w, 'a')))
B = sorted(os.listdir(os.path.join(w, 'b')))
print("submits: %d vs %d" % (len(A), len(B)))
for n in A:
    p, q = os.path.join(w, 'a', n), os.path.join(w, 'b', n)
    a = gzip.decompress(open(p, 'rb').read())
    b = gzip.decompress(open(q, 'rb').read())
    tag = n.split('submit')[-1].split('.')[0]
    if a == b:
        print("submit %s: identical (%d bytes)" % (tag, len(a)))
        continue
    print("submit %s: sizes %d/%d, %d differing bytes"
          % (tag, len(a), len(b), sum(1 for i in range(min(len(a), len(b))) if a[i] != b[i])))
    runs, prev, start = [], None, None
    for i in range(min(len(a), len(b))):
        if a[i] != b[i]:
            if prev is None or i != prev + 1:
                if prev is not None:
                    runs.append((start, prev))
                start = i
            prev = i
    if prev is not None:
        runs.append((start, prev))
    for s, e in runs[:6]:
        lo = (s // 4) * 4
        va = int.from_bytes(a[lo:lo + 4], 'little')
        vb = int.from_bytes(b[lo:lo + 4], 'little')
        print("   off %d: %08x -> %08x (delta %d)" % (lo, va, vb, vb - va))
    if len(runs) > 6:
        print("   ... %d more runs" % (len(runs) - 6))
PY
