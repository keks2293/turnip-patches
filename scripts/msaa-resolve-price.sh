#!/bin/bash
# What a multisample resolve costs, at the top GPU pstate, per shape (backlog P2).
#
# tests/a740-msaa-resolve-bench.c holds the shapes; this only prices them. Each round runs
# every (area, mode) cell once under scripts/gpu-clock-wrap.py, so the mode loop is
# round-robin: a slow-clock stretch hits every mode in the same round instead of one mode's
# whole series. A round is dropped when its gpu_clock line reports a dominant state below
# the top pstate (docs/a740-code-audit-2026-12-01.md 12.6: the devfreq range here is
# 220-680 MHz, a factor 3.09, which is larger than every delta this table is about).
#
# The numbers are gpu_ns medians of the kept rounds, plus the widest same-mode spread, which
# is the floor a delta has to clear to mean anything. Derived columns:
#
#   floor            mode 1  MSAA pass, nothing stored (the resolve is deleted by the driver)
#   non-msaa store   mode 5  one 1x attachment stored
#   samples store    mode 2 - mode 1   writing samples x bytes to memory
#   resolve in RP    mode 0 - mode 2   the CCU resolve next to the store
#   resolve out RP   mode 3 - mode 0   the same data resolved again by vkCmdResolveImage
#   out RP alone     mode 4            vkCmdResolveImage with no render pass at all
#
# Usage:
#   scripts/msaa-resolve-price.sh
#   ROUNDS=12 AREAS="1280x720" SAMPLES=2 scripts/msaa-resolve-price.sh
#   ICD=out/stock27/freedreno_icd.hostout.json scripts/msaa-resolve-price.sh
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
# Not $repo/out: the live artifacts are on the fast disk, $repo/out holds older trees.
icd="${ICD:-/var/home/armada/opencode/out/p71/freedreno_icd.hostout.json}"
bin="${BENCH:-/var/home/armada/opencode/build/a740-msaa-resolve-bench}"
wrap="$repo/scripts/gpu-clock-wrap.py"
rounds="${ROUNDS:-6}"
areas="${AREAS:-640x512 1280x720 1920x1080}"
modes="${MODES:-0 1 2 3 4 5}"
samples="${SAMPLES:-4}"
iters="${ITERS:-40}"
outdir="${OUTDIR:-/tmp/opencode/msaa-resolve-price}"
mkdir -p "$outdir"

# A missing manifest does not fail loudly here: the bench's vkCreateInstance returns
# VK_ERROR_INITIALIZATION_FAILED, the wrapper still prints a gpu_clock line, and every cell
# comes back with med=nan. Say it here instead.
if [ ! -f "$icd" ]; then
   echo "no ICD manifest at $icd" >&2
   exit 1
fi

raw="$outdir/rounds.tsv"
: >"$raw"

for round in $(seq 1 "$rounds"); do
   for area in $areas; do
      for mode in $modes; do
         out="$outdir/r${round}-${area}-m${mode}.txt"
         env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES -u TU_DEBUG \
            VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
            MS_MODE="$mode" MS_W="${area%x*}" MS_H="${area#*x}" \
            MS_SAMPLES="$samples" MS_ITERS="$iters" MS_WARMUP=8 \
            python3 "$wrap" "$bin" >"$out" 2>&1 || true
         med=$(grep -oE 'gpu_ns +median=[0-9]+' "$out" | grep -oE '[0-9]+$' | head -1)
         dom=$(grep -oE 'gpu_clock dominant_mhz=[0-9]+' "$out" | grep -oE '[0-9]+$' | head -1)
         printf "%s\t%s\t%s\t%s\t%s\n" "$round" "$area" "$mode" "${med:-nan}" "${dom:-none}" >>"$raw"
      done
   done
done

# The top pstate is whatever the best round of the whole table saw.
top=$(awk -F'\t' '$5 != "none" {print $5}' "$raw" | sort -n | tail -1)
echo "icd=$icd samples=$samples rounds=$rounds iters=$iters top_pstate_mhz=${top:-unknown}"
echo "kept rounds per cell: $(awk -F'\t' -v t="$top" '$5 == t {c[$2 "-" $3]++} END {for (k in c) printf "%s=%s ", k, c[k]}' "$raw")"

python3 - "$raw" "$top" <<'PY'
import statistics as st
import sys

raw, top = sys.argv[1], sys.argv[2]
vals = {}
for line in open(raw):
    rnd, area, mode, med, dom = line.rstrip("\n").split("\t")
    if dom != top or med == "nan":
        continue
    vals.setdefault((area, mode), []).append(int(med))

areas = sorted({a for a, _ in vals}, key=lambda s: int(s.split("x")[0]))
cells = {}
for a in areas:
    row = {}
    for m in ("0", "1", "2", "3", "4", "5"):
        v = vals.get((a, m))
        if v:
            row[m] = st.median(v)
    cells[a] = row
    spread = max((max(vals[(a, m)]) - min(vals[(a, m)]) for m in row), default=0)

    def d(x, y):
        return (row[x] - row[y]) if x in row and y in row else None

    def f(x):
        return "     n/a" if x is None else f"{x:8.0f}"

    print(f"area {a:>9}  floor{f(row.get('1'))}  1x-store{f(row.get('5'))}  "
          f"samples-store{f(d('2','1'))}  resolve-in-RP{f(d('0','2'))}  "
          f"resolve-out-RP{f(d('3','0'))}  out-RP-alone{f(row.get('4'))}  "
          f"same-cell-spread={spread:.0f} ns  n={len(vals.get((a, '0'), []))}")
PY
