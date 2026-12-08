#!/usr/bin/env bash
# ABBA A/B of one single-phase bench (any bench that prints "gpu_ns median=")
# between two ICDs, with the clock rule.
#
# run-nv12-ab.sh is the two-phase variant (plain/mixed/mutable inside one
# process); this one is for benches whose whole output is one workload, like
# tests/a740-cp-store-bench.c.  Shape and iteration knobs are inherited from the
# caller's environment, so the bench's own CP_STORE_* variables just work.
#
#   BENCH=../out/bench/a740-cp-store-bench BASE_ICD=... CAND_ICD=... \
#       CP_STORE_LAYERS=8 CP_STORE_AREA_W=517 CP_STORE_AREA_H=293 \
#       ROUNDS=4 OUTDIR=results/raw/bench/... scripts/run-ab-bench.sh
#
# The two arms may differ by environment instead of by library, which is how a
# TU_DEBUG steer is priced against itself: one .so, BASE_ENV= against
# CAND_ENV=.  Each is a quoted list of NAME=value assignments applied only to
# that arm's runs, on top of the inherited environment (so shape variables
# still come from the caller):
#
#   BENCH=... BASE_ENV="TU_DEBUG=gmem" CAND_ENV="TU_DEBUG=gmem forcecb" ...
#
# The arm definitions are printed into the summary header and every run's log
# carries its own arm_env line, so a raw directory says which steer produced it.
#
# Every run is wrapped with scripts/gpu-clock-wrap.py.  The summary uses only
# runs whose gpu_clock line reports the top pstate as dominant and prints the
# below_top_pct of every run: the pre-ramp idle is the same on both arms when
# the workload is the same, so a one-sided value says the run is not comparable.
# The floor of a delta is the wider of the two arms' run-to-run spread - a
# difference inside it is not a result (docs/a740-code-audit-2026-12-01.md 12.6).
# Within the top-pstate runs the summary keeps each arm's cluster at its fastest
# run (CLUSTER_TOL, default 15%), because the second GPU-time mode appears inside
# top-pstate runs too - one round at 1 277 291 ns beside its arm's 915 677 in
# results/bench-p63-stack-vs-stock27.log - and averaging it into a floor scores a
# 13% delta as noise. Dropped runs are named, never quietly averaged.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
bin="${BENCH:-$repo/../out/bench/a740-cp-store-bench}"
base="${BASE_ICD:-$repo/../out/nv12-0009/freedreno_icd.hostout.json}"
cand="${CAND_ICD:-$repo/../out/ccu-0043/freedreno_icd.hostout.json}"
rounds="${ROUNDS:-4}"
outdir="${OUTDIR:-/tmp/opencode/ab-bench}"
top="${TOP_MHZ:-680}"
base_env="${BASE_ENV:-}"
cand_env="${CAND_ENV:-}"
# Some benches take the workload as an argument rather than in the environment
# (tests/a740-candidates-bench.c takes [clear|i2b|secondary|cmdbuf]).  It is a
# word list, applied to both arms.
bench_args="${BENCH_ARGS:-}"

[[ -x "$bin" ]] || { echo "bench binary not found: $bin (scripts/build-test.sh)" >&2; exit 1; }
[[ -f "$cand" && -f "$base" ]] || { echo "candidate or baseline ICD missing" >&2; exit 1; }
mkdir -p "$outdir"

wrap=(python3 "$repo/scripts/gpu-clock-wrap.py")

echo "bench=$bin"
echo "candidate=$(basename "$(dirname "$cand")") baseline=$(basename "$(dirname "$base")") rounds=$rounds"
echo "baseline_env=${base_env:-<inherited>}"
echo "candidate_env=${cand_env:-<inherited>}"

for ((r = 1; r <= rounds; r++)); do
    if ((r % 2 == 1)); then
        order=(candidate baseline)
    else
        order=(baseline candidate)
    fi
    for who in "${order[@]}"; do
        icd="$base"
        extra="$base_env"
        [[ "$who" == candidate ]] && { icd="$cand"; extra="$cand_env"; }
        log="$outdir/r${r}-${who}.log"
        echo "== round $r $who"
        # shellcheck disable=SC2086
        env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
            VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" $extra \
            "${wrap[@]}" "$bin" $bench_args > "$log"
        printf 'arm_env %s\n' "${extra:-<inherited>}" >> "$log"
        grep -E "^(device=| *gpu_ns|gpu_clock)" "$log" | sed 's/^/    /'
    done
done

python3 - "$outdir" "$top" <<'PY'
import os, re, statistics, sys

outdir, top = sys.argv[1], int(sys.argv[2])
runs = {}
for name in sorted(os.listdir(outdir)):
    if not name.endswith(".log"):
        continue
    r, who = name[:-4].split("-", 1)
    txt = open(os.path.join(outdir, name), errors="replace").read()
    med = re.search(r"^gpu_ns\s+median=(\d+)", txt, re.M)
    clk = re.search(r"^gpu_clock dominant_mhz=(\d+) top_mhz=(\d+) below_top_pct=([\d.]+)",
                    txt, re.M)
    if not med or not clk:
        print(f"{name}: missing gpu_ns or gpu_clock line")
        continue
    runs.setdefault(who, []).append((int(r[1:]), int(med.group(1)),
                                     int(clk.group(1)), float(clk.group(3))))

agg = {}
tol = float(os.environ.get("CLUSTER_TOL", "0.15"))
for who in ("baseline", "candidate"):
    rows = sorted(runs.get(who, []))
    top_runs = [(n, m) for n, m, dom, _ in rows if dom == top]
    cold = [(n, m, dom) for n, m, dom, _ in rows if dom != top]
    if not top_runs:
        print(f"{who}: no run at the top pstate ({top} MHz); rerun")
        sys.exit(1)
    # A run can sit at the top pstate and still be in the second GPU-time mode
    # (docs/a740-code-audit-2026-12-01.md 12.6) - observed again here as a run
    # 40% above its own arm with dominant_mhz == top_mhz. The clock rule cannot
    # see it, so keep the cluster at the arm's fastest time and name what is
    # outside it. This cannot invent a win: an arm whose runs are all slow keeps
    # its own fast bound, which is still slower than the other arm's.
    fast = min(m for _, m in top_runs)
    keep = [m for _, m in top_runs if m <= fast * (1.0 + tol)]
    slow = [(n, m) for n, m in top_runs if m > fast * (1.0 + tol)]
    if not keep:
        keep = [m for _, m in top_runs]
    agg[who] = keep
    print(f"{who:<10} n={len(keep)} medians={' '.join(str(x) for x in keep)} "
          f"spread={max(keep) - min(keep)} dropped(cold)={cold or 'none'} "
          f"dropped(second-mode>{int(tol * 100)}% over {fast})={slow or 'none'} "
          f"below_top_pct={[b for _, _, _, b in rows]}")
    if len(keep) < 3:
        print(f"{who}: only {len(keep)} comparable runs; the floor is unreliable, rerun")

mb, mc = statistics.median(agg["baseline"]), statistics.median(agg["candidate"])
floor = max(max(agg["baseline"]) - min(agg["baseline"]),
            max(agg["candidate"]) - min(agg["candidate"]))
d = mc - mb
print(f"\ngpu_ns median: baseline {mb} -> candidate {mc}  ({d:+.0f} ns, {d / mb * 100:+.2f}%)")
print(f"floor (wider arm's spread) = {floor}  ->  |delta|/floor = {abs(d) / floor if floor else float('inf'):.2f}")
print("inside the floor: not a result" if abs(d) <= floor else
      "outside the floor: priced")
PY
