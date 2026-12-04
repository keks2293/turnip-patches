#!/bin/bash
# ABBA runner for a740-rp-bench, the many-tile / many-renderpass vehicle.
#
# This is the vehicle for the per-renderpass and per-tile findings of
# docs/a740-code-audit-2026-12-01.md (PS-1, PS-3, PS-5, PS-6, PS-7) and for the
# 0052 LRZ tile-flip candidate, which needed a workload with real tiles: the
# earlier microbenches ran at 512x512, i.e. 1x4/1x1 tiles with
# binning_useful == 0, so a per-tile saving cannot show up in them at all.
#
# Usage:
#   BASE_ICD=out/sparse-tiled-guard/freedreno_icd.hostout.json \
#   CAND_ICD=out/lrz-tile-flip/freedreno_icd.hostout.json \
#   ROUNDS=3 RP_CYCLES=24 scripts/run-rp-bench-ab.sh
#
# Tunables passed through to the probe: RP_W RP_H RP_DRAWS RP_CYCLES RP_VARY
# RP_LRZ_CASE.  Driver-side steers that are useful to set here: TU_AUTOTUNE_ALGO
# (default|prefer_gmem|prefer_sysmem), TU_AUTOTUNE_FLAGS, TU_DEBUG.
#
# BASE_ENV and CAND_ENV are extra VAR=VAL assignments applied to one arm each, so
# the same .so can be A/B'd against itself through the environment:
#
#   BASE_ICD=out/x/freedreno_icd.hostout.json CAND_ICD=out/x/freedreno_icd.hostout.json \
#   BASE_ENV='RP_LRZ_CASE=0' CAND_ENV='RP_LRZ_CASE=1' ENVNAME=lrz-case/0-vs-1 \
#   scripts/run-rp-bench-ab.sh
#
# In that mode point both ICDs at the same build; only the environment differs.
#
# Reading the output: gpu_ns/cpu_ns/begin_ns/end_ns/bind_ns/barrier_ns are
# medians over the cycles of one run; the aggregate at the end is the
# median-of-run-medians per driver. Only the medians are statements about
# performance - see docs/a740-packet-count-evidence.md. A difference smaller
# than the run-to-run spread of the *same* driver is not a result; if in doubt,
# compare a candidate against another build of the same source first.
#
# One GPU workload at a time: do not run CTS, a game, or a second instance of
# this script alongside.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
bin="${RP_BIN:-/var/home/armada/opencode/build/a740-rp-bench}"
cand="${CAND_ICD:-$repo/out/lrz-tile-flip/freedreno_icd.hostout.json}"
base="${BASE_ICD:-$repo/out/sparse-tiled-guard/freedreno_icd.hostout.json}"
rounds="${ROUNDS:-3}"
envname="${ENVNAME:-default}"
outdir="${OUTDIR:-$repo/results/raw/rp-bench/$envname}"
base_env="${BASE_ENV:-}"
cand_env="${CAND_ENV:-}"

# The GPU clock is part of the measurement and not part of the driver: the devfreq
# governor (simple_ondemand, 50 us polling, 220-680 MHz here) can hold a whole run
# at 475 MHz, which is 1.4x gpu_ns for identical commands.  Wrapping the probe puts
# a gpu_clock line in every log so a low-clock run cannot be read as a regression;
# scripts/curate-rp-bench-log.py reports the state of each run and separates runs
# that were not at the top state.  See scripts/clock-attribution.py.
wrap=(python3 "$repo/scripts/gpu-clock-wrap.py")

[[ -x "$bin" ]] || { echo "probe binary not found: $bin (build it with scripts/build-test.sh)" >&2; exit 1; }
[[ -f "$cand" && -f "$base" ]] || { echo "candidate or baseline ICD missing" >&2; exit 1; }
mkdir -p "$outdir"

echo "probe=$bin"
echo "candidate=$(basename "$(dirname "$cand")") baseline=$(basename "$(dirname "$base")") rounds=$rounds"
echo "shape: w=${RP_W:-1600} h=${RP_H:-900} draws=${RP_DRAWS:-8} cycles=${RP_CYCLES:-24} vary=${RP_VARY:-0}"

for ((r = 1; r <= rounds; r++)); do
    if ((r % 2 == 1)); then
        order=(candidate baseline)
    else
        order=(baseline candidate)
    fi
    for who in "${order[@]}"; do
        if [[ "$who" == candidate ]]; then
            icd="$cand"
        else
            icd="$base"
        fi
        log="$outdir/r${r}-${who}.log"
        # BASE_ENV / CAND_ENV let one driver be compared against itself under
        # different environment steers (RP_LRZ_CASE, TU_DEBUG, TU_AUTOTUNE_ALGO).
        # The arms still alternate in ABBA order, so drift protects an env-only
        # comparison exactly as it protects a two-build one.
        arm_env="$base_env"
        [[ "$who" == candidate ]] && arm_env="$cand_env"
        read -ra armenv <<< "$arm_env"
        echo "== round $r $who ${arm_env:+[$arm_env]}"
        {
            echo "arm_env=${arm_env:-<none>}"
            "${wrap[@]}" env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
                VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
                "${armenv[@]}" "$bin"
        } > "$log"
        grep -E "^(device|gpu_clock)" "$log" | sed 's/^/    /'
        grep -E "^(device|cpu_ns|record_ns|sync_ns|gpu_ns|begin_ns|end_ns|bind_ns|barrier_ns|rss_kb)" "$log" |
            sed "s/^/  $who /"
    done
done

python3 - "$outdir" <<'PY'
import os, re, statistics, sys, collections

outdir = sys.argv[1]
metrics = ("cpu_ns", "record_ns", "sync_ns", "gpu_ns", "begin_ns", "end_ns", "bind_ns", "barrier_ns")
runs = collections.defaultdict(lambda: collections.defaultdict(list))

for name in sorted(os.listdir(outdir)):
    if not name.endswith(".log"):
        continue
    who = name.rsplit("-", 1)[1][:-4]
    text = open(os.path.join(outdir, name), errors="replace").read()
    for m in metrics:
        hit = re.search(rf"^{m}\s+median=(\d+)", text, re.M)
        if hit:
            runs[who][m].append(int(hit.group(1)))

print()
print("median of run medians (ns), with the spread of the runs of the same driver")
hdr = f"{'metric':<11} {'baseline':>12} {'spread':>9} {'candidate':>12} {'spread':>9} {'delta':>10} {'delta %':>8}"
print(hdr)
for m in metrics:
    b, c = runs["baseline"].get(m, []), runs["candidate"].get(m, [])
    if not b or not c:
        print(f"{m:<11} {'-':>12} {'-':>9} {'-':>12} {'-':>9}   (incomplete)")
        continue
    mb, mc = statistics.median(b), statistics.median(c)
    # spread = max-min of that driver's own run medians: the honest noise floor
    # of this comparison, measured on identical source.
    sb, sc = max(b) - min(b), max(c) - min(c)
    d = mc - mb
    pct = (d / mb * 100.0) if mb else 0.0
    flag = "*" if abs(d) > max(sb, sc) else " "
    print(f"{m:<11} {mb:>12} {sb:>9} {mc:>12} {sc:>9} {d:>+9} {pct:>+7.1f}% {flag}")

print()
print("A '*' marks a delta larger than the widest same-driver spread. That is the")
print("only comparison this script is allowed to call a difference; everything else")
print("is inside run-to-run noise and must not be reported as an effect.")
print("raw logs:", outdir)
PY
