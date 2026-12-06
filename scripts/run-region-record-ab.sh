#!/bin/bash
# ABBA runner for a740-region-record-bench: prices the multi-region / multi-range
# command families of tu_clear_blit.cc, which the many-tile vehicle cannot reach.
#
# run-rp-bench-ab.sh is the right tool for gpu_ns of a render-pass frame.  This one
# exists because the hoist family's cost is CPU time inside vkCmd* recording, so the
# metric is a per-family per-command nanosecond figure and the verdict is paired per
# round rather than median-of-medians: with a 2 us signal on a 44 us workload, the
# run-to-run spread of one arm swallows an unpaired difference (the same reason the
# fast-clear dirty write needed pairing to be seen at all, results/rp-lrz-area.log).
#
# Usage:
#   BASE_ICD=out/p66-a/freedreno_icd.hostout.json \
#   CAND_ICD=out/p67-hoists/freedreno_icd.hostout.json \
#   ROUNDS=5 scripts/run-region-record-ab.sh
#
# Shape knobs passed through: RG_CYCLES RG_CMDS RG_REGIONS RG_SIZE RG_IMG_W RG_IMG_H
# RG_SUBMIT RG_ONLY.  BASE_ENV / CAND_ENV add per-arm assignments, so one library can
# be A/B'd against itself through the environment (RG_ONLY=blit on one side is how a
# single family's gpu_ns is taken on its own).
#
# Reading the output: every metric line is a median over the cycles of one run, so
# the aggregate prints, per metric, each arm's median-of-run-medians with its own
# run-to-run spread (the noise floor), the median of the per-round paired deltas, and
# how many rounds moved the same way.  A delta inside the wider same-arm spread is not
# a result; sign agreement across rounds is the stronger evidence, and both are shown.
#
# One GPU workload at a time: do not run CTS, a game, or another bench alongside.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
bin="${RG_BENCH:-$repo/../build/a740-region-record-bench}"
base="${BASE_ICD:-$repo/../out/p66-a/freedreno_icd.hostout.json}"
cand="${CAND_ICD:-$repo/../out/p67-hoists/freedreno_icd.hostout.json}"
rounds="${ROUNDS:-5}"
envname="${ENVNAME:-default}"
outdir="${OUTDIR:-$repo/results/raw/region-record/$envname}"
base_env="${BASE_ENV:-}"
cand_env="${CAND_ENV:-}"

# The clock is part of a gpu_ns measurement and not part of the driver, so every run
# is wrapped to record the devfreq state it ran in (see run-rp-bench-ab.sh).  It says
# nothing about the record_ns metrics, which are CPU-side, but a gpu_ns line taken at
# 475 MHz would otherwise read as a regression.
wrap=(python3 "$repo/scripts/gpu-clock-wrap.py")

[[ -x "$bin" ]] || { echo "bench binary not found: $bin (scripts/build-test.sh)" >&2; exit 1; }
[[ -f "$cand" && -f "$base" ]] || { echo "candidate or baseline ICD missing" >&2; exit 1; }
mkdir -p "$outdir"

echo "bench=$bin"
echo "candidate=$(basename "$(dirname "$cand")") baseline=$(basename "$(dirname "$base")") rounds=$rounds"
echo "shape: cycles=${RG_CYCLES:-400} cmds=${RG_CMDS:-4} regions=${RG_REGIONS:-16}" \
     "size=${RG_SIZE:-4096} img=${RG_IMG_W:-256} submit=${RG_SUBMIT:-1} only=${RG_ONLY:-all}"
echo "baseline_env=${base_env:-<inherited>} candidate_env=${cand_env:-<inherited>}"

for ((r = 1; r <= rounds; r++)); do
    if ((r % 2 == 1)); then
        order=(candidate baseline)
    else
        order=(baseline candidate)
    fi
    for who in "${order[@]}"; do
        icd="$base"
        arm_env="$base_env"
        [[ "$who" == candidate ]] && { icd="$cand"; arm_env="$cand_env"; }
        log="$outdir/r${r}-${who}.log"
        echo "== round $r $who ${arm_env:+[$arm_env]}"
        read -ra armenv <<< "$arm_env"
        {
            echo "arm_env=${arm_env:-<none>}"
            "${wrap[@]}" env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
                VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
                "${armenv[@]}" "$bin"
        } > "$log"
        grep -E "^(device|shape|gpu_clock)" "$log" | sed 's/^/    /'
        grep -E "^[a-z0-9_]+_ns +median=" "$log" | sed "s/^/  $who /"
    done
done

python3 - "$outdir" <<'PY'
import os, re, statistics, sys, collections

outdir = sys.argv[1]
metrics = []
runs = collections.defaultdict(lambda: collections.defaultdict(dict))

for name in sorted(os.listdir(outdir)):
    if not name.endswith(".log"):
        continue
    m = re.match(r"r(\d+)-(baseline|candidate)\.log", name)
    if not m:
        continue
    rnd, who = int(m.group(1)), m.group(2)
    txt = os.path.join(outdir, name)
    body = open(txt, errors="replace").read()
    for metric, value in re.findall(r"^([a-z0-9_]+_ns)\s+median=(\d+)", body, re.M):
        if metric not in metrics:
            metrics.append(metric)
        runs[metric][who][rnd] = int(value)

if not metrics:
    print("no metric lines found")
    sys.exit(1)

common = sorted(set(runs[metrics[0]]["baseline"]) & set(runs[metrics[0]]["candidate"]))
print()
print(f"paired over {len(common)} rounds (ABBA), ns")
print(f"{'metric':<11} {'baseline':>10} {'spread':>8} {'candidate':>10} {'spread':>8} "
      f"{'paired med':>11} {'delta %':>8} {'same sign':>10}  verdict")
for metric in metrics:
    b = runs[metric]["baseline"]
    c = runs[metric]["candidate"]
    rounds_ok = [r for r in common if r in b and r in c]
    if not rounds_ok:
        continue
    deltas = [c[r] - b[r] for r in rounds_ok]
    mb, mc = statistics.median(b[r] for r in b), statistics.median(c[r] for r in c)
    sb = max(b.values()) - min(b.values())
    sc = max(c.values()) - min(c.values())
    md = statistics.median(deltas)
    neg = sum(1 for d in deltas if d < 0)
    pos = sum(1 for d in deltas if d > 0)
    same = max(neg, pos)
    floor = max(sb, sc)
    verdict = ("inside the floor" if abs(md) <= floor else
               "priced" if same == len(deltas) else "priced, sign not unanimous")
    print(f"{metric:<11} {mb:>10} {sb:>8} {mc:>10} {sc:>8} {md:>+11.0f} "
          f"{(md / mb * 100 if mb else 0):>+7.1f}% {same:>7}/{len(deltas)}  {verdict}")

print()
print("spread = max-min of that arm's own run medians, i.e. the noise floor of this")
print("comparison measured on identical code.  paired med = median over rounds of")
print("(candidate - baseline) for that round.  A delta inside the floor is not a")
print("result; outside it, the sign count says how many rounds moved that way.")
print("raw logs:", outdir)
PY
