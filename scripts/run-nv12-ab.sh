#!/usr/bin/env bash
# ABBA A/B of the NV12 bench (tests/a740-nv12-bench.c) between two ICDs.
#
# Default: baseline = the shipped p61 line (mutable NV12 stays linear),
# candidate = the same line with 0009 reapplied (mutable NV12 stays tiled
# without UBWC).  The bench itself also compares plain-vs-mutable inside one
# build; this script is what prices 0009 across builds.
#
#   BASE_ICD=... CAND_ICD=... ROUNDS=3 scripts/run-nv12-ab.sh
#
# Every run is wrapped with scripts/gpu-clock-wrap.py, so each log carries the
# gpu_clock line; the summary flags any phase whose runs were not at the top
# pstate (see docs/a740-code-audit-2026-12-01.md 12.6 for why).
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
bin="${BENCH_BIN:-$repo/../out/bench/a740-nv12-bench}"
cand="${CAND_ICD:-$repo/../out/nv12-0009/freedreno_icd.hostout.json}"
base="${BASE_ICD:-$repo/out/release-p61/freedreno_icd.hostout.json}"
rounds="${ROUNDS:-3}"
outdir="${OUTDIR:-$repo/results/raw/bench/nv12-0009-vs-p61}"

[[ -x "$bin" ]] || { echo "bench binary not found: $bin (scripts/build-test.sh)" >&2; exit 1; }
[[ -f "$cand" && -f "$base" ]] || { echo "candidate or baseline ICD missing" >&2; exit 1; }
mkdir -p "$outdir"

wrap=(python3 "$repo/scripts/gpu-clock-wrap.py")

echo "bench=$bin"
echo "candidate=$(basename "$(dirname "$cand")") baseline=$(basename "$(dirname "$base")") rounds=$rounds"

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
        echo "== round $r $who"
        {
            "${wrap[@]}" env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
                VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
                "$bin"
        } > "$log"
        grep -E "^(device=|verify=|gpu_clock)" "$log" | sed 's/^/    /'
        grep -E "^phase=" "$log" | sed "s/^/  $who /"
    done
done

python3 - "$outdir" <<'PY'
import os, re, statistics, sys, collections

outdir = sys.argv[1]
# phase -> who -> list of per-round gpu_ns medians (the bench already prints a
# median over its internal iterations; ABBA over rounds on top of that).
vals = collections.defaultdict(lambda: collections.defaultdict(list))
clocks = collections.defaultdict(list)
for name in sorted(os.listdir(outdir)):
    if not name.endswith(".log"):
        continue
    who = name.rsplit("-", 1)[1][:-4]
    txt = open(os.path.join(outdir, name), errors="replace").read()
    for m in re.finditer(r"^phase=(\S+) gpu_ns median=(\d+)", txt, re.M):
        vals[m.group(1)][who].append(int(m.group(2)))
    m = re.search(r"^gpu_clock dominant_mhz=(\d+) top_mhz=(\d+) below_top_pct=([\d.]+)",
                  txt, re.M)
    if m:
        clocks[who].append((int(m.group(1)), int(m.group(2)), float(m.group(3))))

print("\nphase      baseline medians                       candidate medians                      delta")
for phase in ("plain", "mixed", "mutable"):
    b, c = vals[phase].get("baseline", []), vals[phase].get("candidate", [])
    if not b or not c:
        print(f"{phase:<10} missing runs")
        continue
    mb, mc = statistics.median(b), statistics.median(c)
    spread_b = max(b) - min(b)
    spread_c = max(c) - min(c)
    delta = (mc - mb) / mb * 100.0
    print(f"{phase:<10} " +
          " ".join(f"{x:>8}" for x in b) + f"  (spread {spread_b:>7}) | " +
          " ".join(f"{x:>8}" for x in c) + f"  (spread {spread_c:>7}) | " +
          f"{mc - mb:>+9.0f} ns ({delta:+.2f}%)")

for who in ("baseline", "candidate"):
    cl = clocks.get(who, [])
    bad = [c for c in cl if c[0] != c[1] or c[2] > 5.0]
    print(f"clock {who}: {cl or 'none'}" + ("  <-- NOT top pstate" if bad else ""))
PY
