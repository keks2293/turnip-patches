#!/bin/bash
# Re-price candidate 0048 (MSAA slow GMEM store setup hoist) with the clock rule.
#
# results/bench-0048-msaa-store.log measured -40.6% gpu median on the 4-layer MSAA
# slow-store microbench, but the candidate was bimodal: rounds came out at 12.0 us or
# 26-35 us while the base sat at 20.6 us every time.  A 2.9x candidate spread against a
# 3.09x devfreq range (220-680 MHz, simple_ondemand) is what a cold-clock round looks
# like, and that log predates the clock wrapper (docs/a740-code-audit-2026-12-01.md 12.6).
# So the bimodality that kept 0048 a candidate may have been the governor, not the patch.
#
# Both arms are the builds 0048 was accepted on (out/gmem-alloc-base vs out/msaa-store-setup),
# so this prices the patch and nothing else.  Runs whose gpu_clock line reports a dominant
# clock below the top pstate are dropped, and the floor is the widest spread of the same arm.
#
#   scripts/msaa-store-bench.sh              # 8 ABBA rounds
#   ROUNDS=12 BASE_ICD=... CAND_ICD=... scripts/msaa-store-bench.sh
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
bin="${BENCH:-/var/home/armada/opencode/build/a740-msaa-store-bench}"
base_icd="${BASE_ICD:-$repo/out/gmem-alloc-base/freedreno_icd.hostout.json}"
cand_icd="${CAND_ICD:-$repo/out/msaa-store-setup/freedreno_icd.hostout.json}"
rounds="${ROUNDS:-8}"
outdir="${OUTDIR:-$repo/results/raw/msaa-store-bench-clk}"
top="${TOP_MHZ:-680}"

[[ -x "$bin" ]] || { echo "bench missing: $bin (scripts/build-test.sh)" >&2; exit 1; }
mkdir -p "$outdir"

for r in $(seq 1 "$rounds"); do
    for arm in base cand; do
        icd="$base_icd"; [[ "$arm" == cand ]] && icd="$cand_icd"
        env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES -u TU_DEBUG \
            VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
            TU_DEBUG=gmem,unaligned_store \
            python3 "$repo/scripts/gpu-clock-wrap.py" "$bin" \
            > "$outdir/r$r-$arm.log" 2>&1
        printf "r%-3s %-5s gpu=%-8s %s\n" "$r" "$arm" \
            "$(grep -o 'gpu_ns median=[0-9]*' "$outdir/r$r-$arm.log" | cut -d= -f2)" \
            "$(grep -o 'dominant_mhz=[0-9]*' "$outdir/r$r-$arm.log" || echo 'clock=none')"
    done
done

python3 - "$outdir" "$top" <<'PY'
import os, re, statistics, sys
outdir, top = sys.argv[1], int(sys.argv[2])
runs = {}
for name in sorted(os.listdir(outdir)):
    if not name.endswith('.log'):
        continue
    r, arm = name[:-4].split('-', 1)
    txt = open(os.path.join(outdir, name), errors='replace').read()
    med = int(re.search(r'gpu_ns median=(\d+)', txt).group(1))
    dom = re.search(r'dominant_mhz=(\d+)', txt)
    runs.setdefault(arm, []).append((int(r[1:]), med, int(dom.group(1)) if dom else -1))

def pick(rows):
    clean = [m for _, m, dom in rows if dom == top]
    dropped = [(r, m, dom) for r, m, dom in rows if dom != top]
    return clean, dropped

print()
print('gpu_ns median per round, runs at the top pstate only (dominant_mhz=%d)' % top)
agg = {}
for arm in ('base', 'cand'):
    clean, dropped = pick(runs[arm])
    if not clean:
        sys.exit('no clock-clean %s runs; rerun with more rounds' % arm)
    agg[arm] = clean
    print('  %-5s n=%d  med=%d  min=%d  max=%d  dropped(cold)=%s'
          % (arm, len(clean), statistics.median(clean), min(clean), max(clean), dropped))

mb, mc = statistics.median(agg['base']), statistics.median(agg['cand'])
floor = max(max(agg['base']) - min(agg['base']), max(agg['cand']) - min(agg['cand']))
d = mc - mb
print('  delta=%d ns (%.2f%%)  floor=%d  -> %s'
      % (d, 100.0 * d / mb, floor, 'RESULT' if abs(d) > floor else 'inside spread'))
pairs = {}
for arm in ('base', 'cand'):
    for r, m, dom in runs[arm]:
        if dom == top:
            pairs.setdefault(r, {})[arm] = m
both = [(r, v['base'], v['cand']) for r, v in sorted(pairs.items()) if len(v) == 2]
won = sum(1 for _, b, c in both if c < b)
print('  paired rounds with both arms clock-clean: %d, candidate ahead in %d' % (len(both), won))
for r, b, c in both:
    print('    round %-3s base=%-8d cand=%-8d %+.2f%%' % (r, b, c, 100.0 * (c - b) / b))
PY
