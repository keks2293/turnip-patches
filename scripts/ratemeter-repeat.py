#!/usr/bin/env python3
"""Run-to-run floor of one arm, and candidate deltas, from gpu-ratemeter logs.

`scripts/ratemeter-ab-report.py` answers "how big is the difference"; this answers
"how big is a difference with no change at all", which is the number the first one
has to clear.  Two same-arm logs of the same test give the floor; two arms give the
candidate.

  scripts/ratemeter-repeat.py <dir> <tag> <arm> [<arm2>] [threshold]

  scripts/ratemeter-repeat.py results/raw/ratemeter/47708 imgbw base            # floor
  scripts/ratemeter-repeat.py results/raw/ratemeter/47708 imgbw base 47708      # A/B

Per row the value columns are reduced to one median percentage delta, so a row with
many columns (ms per exec-size) reports one number.  A row is *reproducible* when it
passes the threshold in both measured rounds with the same sign: a row large in one
round only is drift, and the count of those is itself part of the floor.  With one
arm the pairs are warmup-vs-round1 and round1-vs-round2 of that same arm.

Reads <dir>/<tag>.<warmup|r1|r2>-<arm>.log as written by scripts/run-ratemeter-ab.sh.
"""
import statistics
import sys
from pathlib import Path

if len(sys.argv) < 4:
    sys.exit(__doc__)

d, tag, arm_a = Path(sys.argv[1]), sys.argv[2], sys.argv[3]
arm_b = sys.argv[4] if len(sys.argv) > 4 else arm_a
threshold = float(sys.argv[5]) if len(sys.argv) > 5 else 2.0


def row_map(path):
    rows = {}
    for line in path.read_text().splitlines():
        if not line.startswith("vk."):
            continue
        # Names may hold ':' and spaces (shader variants), so split on commas and
        # require every field after the name to be a number.
        parts = [p.strip() for p in line.split(",")]
        if len(parts) < 2:
            continue
        try:
            rows[parts[0]] = [float(p) for p in parts[1:] if p]
        except ValueError:
            continue
    return rows


def deltas(log_a, log_b):
    a, b = row_map(d / log_a), row_map(d / log_b)
    out = {}
    for name, va in a.items():
        vb = b.get(name)
        if not vb or len(va) != len(vb):
            continue
        pct = [100.0 * (y / x - 1.0) for x, y in zip(va, vb) if x > 0]
        if pct:
            out[name] = statistics.median(pct)
    return out


same_arm = arm_a == arm_b
pairs = []
if same_arm:
    warm, r1, r2 = (f"{tag}.warmup-{arm_a}.log", f"{tag}.r1-{arm_a}.log",
                    f"{tag}.r2-{arm_a}.log")
    if Path(d / warm).exists() and Path(d / r1).exists():
        pairs.append(("warm..r1", deltas(warm, r1)))
    if Path(d / r1).exists() and Path(d / r2).exists():
        pairs.append(("r1..r2", deltas(r1, r2)))
else:
    for r in (1, 2):
        fa, fb = f"{tag}.r{r}-{arm_a}.log", f"{tag}.r{r}-{arm_b}.log"
        if Path(d / fa).exists() and Path(d / fb).exists():
            pairs.append((f"r{r}", deltas(fa, fb)))

if not pairs:
    sys.exit(f"no comparable {tag} logs for {arm_a}/{arm_b} in {d}")

names = set.intersection(*(set(v) for _, v in pairs))
if not names:
    sys.exit(f"{tag}: {arm_a} -> {arm_b}: no rows share a name and a column count")
label = "same-arm floor" if same_arm else f"{arm_a} -> {arm_b}"
print(f"{tag}: {label}, {len(names)} rows in common, threshold {threshold}%")
for name, v in pairs:
    big = {n for n in names if abs(v[n]) >= threshold}
    print(f"  {name:>9}: median |delta| {statistics.median(abs(v[n]) for n in names):.2f}%,"
          f" rows >= {threshold}%: {len(big)}")

if len(pairs) > 1:
    over = [set(n for n in names if abs(v[n]) >= threshold) for _, v in pairs]
    signs = set.intersection(*[
        {n for n in names if v[n] * pairs[0][1][n] > 0} for _, v in pairs])
    repro = set.intersection(*over) & signs
    print(f"  reproducible in every round: {len(repro)}")
    for n in sorted(repro, key=lambda n: -abs(pairs[0][1][n]))[:10]:
        print("   " + "  ".join(f"{rn} {v[n]:+6.2f}" for rn, v in pairs) + f"   {n}")
