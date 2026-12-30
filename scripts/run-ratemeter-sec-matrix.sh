#!/bin/bash
# Does -secondary move anything for a driver that drops a secondary command buffer's autotune
# batch?  Four runs of the same test: two drivers (with and without 0091) x two recording
# structures (primary, secondary).  The comparison that prices the patch is the pair of rows
# of one driver across the two modes - the pair of arms inside one mode is the control.
#
#   TESTS="prim" scripts/run-ratemeter-sec-matrix.sh
set -uo pipefail

repo=/var/home/armada/opencode/turnip-patches
ratemeter=${RATEMETER:-/var/home/armada/opencode/out/ratemeter-sec/gpu-ratemeter}
out=${OUTDIR:-/var/home/armada/opencode/results/raw/ratemeter/sec-full}
tests=${TESTS:-prim}
freq=${FREQ:-680}
cd "$repo"

declare -A arms
arms[no0091]=/var/home/armada/opencode/out/minimal-bw-squashed/freedreno_icd.hostout.json
arms[with0091]=/var/home/armada/opencode/out/cand-0091-bw/freedreno_icd.hostout.json
arms[p85]=/var/home/armada/opencode/out/p85/freedreno_icd.hostout.json
[[ -n ${ARM:-} ]] || ARM="no0091 with0091 p85"

scripts/gpu-clock-pin.sh on
trap 'scripts/gpu-clock-pin.sh off >/dev/null 2>&1' EXIT

for test in $tests; do
   for mode in primary secondary; do
      extra=""
      [[ $mode == secondary ]] && extra="-secondary"
      for name in $ARM; do
         mkdir -p "$out/$mode"
         log="$out/$mode/${test//./_}-${name}.log"
         echo "-- $test $mode $name ($(date +%H:%M:%S))"
         env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
             VK_DRIVER_FILES="${arms[$name]}" VK_ICD_FILENAMES="${arms[$name]}" \
             "$ratemeter" "-freq=$freq" $extra "vk.$test" > "$log" 2>&1 || echo "   FAILED (see $log)"
      done
   done
done

scripts/gpu-clock-pin.sh off >/dev/null
trap - EXIT

python3 - "$out" "$tests" "$ARM" <<'PY'
import os, re, sys, glob

out, tests, arms = sys.argv[1], sys.argv[2].split(), sys.argv[3].split()

def read(path):
    rows = {}
    if not os.path.exists(path):
        return rows
    for line in open(path, errors="replace"):
        m = re.match(r"^(vk\.\S+)\s*,(.*)$", line.strip())
        if not m or "Number of" in line:
            continue
        vals = [v.strip() for v in m.group(2).split(",")]
        try:
            rows[m.group(1)] = [float(v) for v in vals]
        except ValueError:
            continue
    return rows

for test in tests:
    label = test.replace(".", "_")
    for arm in arms:
        p = read(os.path.join(out, "primary", f"{label}-{arm}.log"))
        s = read(os.path.join(out, "secondary", f"{label}-{arm}.log"))
        flagged = []
        for name, pv in p.items():
            sv = s.get(name)
            if not sv or len(sv) != len(pv):
                continue
            for i, (a, b) in enumerate(zip(pv, sv)):
                if a <= 0 or b <= 0:
                    continue
                d = 100.0 * (b - a) / a
                if abs(d) >= 5.0:
                    flagged.append((abs(d), name, i, a, b, d))
        flagged.sort(reverse=True)
        print(f"== {test} {arm}: secondary vs primary, |delta| >= 5%: {len(flagged)} of the cells")
        for _, name, i, a, b, d in flagged[:12]:
            print(f"   {name} col{i}: {a:.2f} -> {b:.2f}  {d:+.1f}%")

# The control half of the matrix: inside one recording structure the drivers
# differ only by the patch, so a cell that moves here is not about secondaries.
for test in tests:
    label = test.replace(".", "_")
    for mode in ("primary", "secondary"):
        rows = {arm: read(os.path.join(out, mode, f"{label}-{arm}.log")) for arm in arms}
        for arm in arms[1:]:
            flagged = []
            for name, bv in rows[arms[0]].items():
                av = rows[arm].get(name)
                if not av or len(av) != len(bv):
                    continue
                for i, (a, b) in enumerate(zip(bv, av)):
                    if a <= 0 or b <= 0:
                        continue
                    d = 100.0 * (b - a) / a
                    if abs(d) >= 5.0:
                        flagged.append((abs(d), name, i, a, b, d))
            flagged.sort(reverse=True)
            print(f"== {test} {mode}: {arm} vs {arms[0]}, |delta| >= 5%: {len(flagged)}")
            for _, name, i, a, b, d in flagged[:8]:
                print(f"   {name} col{i}: {a:.2f} -> {b:.2f}  {d:+.1f}%")
PY
