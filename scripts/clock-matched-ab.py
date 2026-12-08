#!/usr/bin/env python3
"""Read an A/B directory the way this host's GPU clock requires.

Why this exists.  The devfreq governor can serve one run of identical source at 220 MHz and the
next at 680 MHz, so a run of `results/raw/rp-bench/<ab>/r1-baseline.log` and its `r1-candidate.log`
may not have measured the same thing at all.  scripts/gpu-clock-wrap.py records the state per run
(the gpu_clock line), scripts/gpu-clock-pin.sh removes the low states for a measurement, and this
script is how a captured A/B is read afterwards.  It exists because a small effect was reported on
unmatched data and did not survive matching.

Three rules, in order of how much they cost:

1. Report the clock state of both arms of every round.  A round whose arms disagree
   (dominant_mhz differs, or either spent a share of its time below the top state) is kept in the
   "all rounds" number and called out, because the disagreement is the thing being measured past.

2. Pair by cycle, not by round median.  The arms alternate within a round (ABBA), so cycle i of
   the baseline run and cycle i of the candidate run are the two measurements of one state of the
   machine; the median over 60 cycles of each is one number per round and throws the shape away.

3. Resample ROUNDs in the bootstrap, never cycles.  Cycles inside one round share a clock state,
   a thermal state and a memory state, so treating 60 cycles as 60 independent observations makes
   the interval collapse onto the point estimate - a CI of [-1093, -1093] on 304 cycles is not a
   confidence interval, it is the estimate printed three times.  Resampling rounds keeps the only
   unit that actually varies.

Verdicts, using the project's own rule: an effect exists if the paired median delta is outside the
same-side spread (the range of per-round medians within one arm).  Inside it, the honest word is
"no difference", however consistent the sign is.  The sign test is printed as supporting detail
with its exact two-sided p, never as the verdict on its own: 8 of 8 same-signed rounds is
p = 0.008 while the same delta can sit inside the run spread.

Usage:
  scripts/clock-matched-ab.py DIR [DIR ...]
  WARMUP=2 scripts/clock-matched-ab.py results/raw/rp-bench/gate0074pin-s2-320x256-d16
"""

import os
import random
import re
import statistics
import sys

RE_CLOCK = re.compile(r"gpu_clock dominant_mhz=(\d+) top_mhz=(\d+) below_top_pct=([\d.]+)")
RE_CYCLE = re.compile(r"^cycle=(\d+) gpu_ns=(\d+)", re.M)
RE_HEAD = re.compile(r"^device=.*?w=(\d+) h=(\d+) draws=(\d+) cycles=(\d+).*?shape=(\d+)", re.M)

WARMUP = int(os.environ.get("WARMUP", "2"))
ROUNDS_BOOT = int(os.environ.get("BOOTSTRAP", "4000"))


def read_run(path):
    """(cycles, clock tuple) from one probe log, or None if it is not a timed run."""
    text = open(path, errors="replace").read()
    cycles = [int(ns) for _, ns in RE_CYCLE.findall(text)]
    if not cycles:
        return None
    clk = RE_CLOCK.search(text)
    return {
        "cycles": cycles[WARMUP:],
        "dominant": int(clk.group(1)) if clk else None,
        "top": int(clk.group(2)) if clk else None,
        "below_top_pct": float(clk.group(3)) if clk else None,
        "head": RE_HEAD.search(text),
    }


def load(directory):
    """round -> {'base': run, 'cand': run} for one A/B directory."""
    rounds = {}
    for name in sorted(os.listdir(directory)):
        m = re.match(r"r(\d+)-(baseline|candidate)\.log$", name)
        if not m:
            continue
        run = read_run(os.path.join(directory, name))
        if run is None:
            continue
        side = "base" if m.group(2) == "baseline" else "cand"
        rounds.setdefault(int(m.group(1)), {})[side] = run
    return {r: v for r, v in rounds.items() if len(v) == 2}


def paired(base, cand):
    n = min(len(base), len(cand))
    return [c - b for b, c in zip(base[:n], cand[:n])]


def cluster_bootstrap(round_deltas, seed=20240607):
    """95% percentile CI for the median paired delta, resampling whole rounds.

    round_deltas: list of per-round lists of cycle deltas.  Each bootstrap draw picks len(rounds)
    rounds with replacement and pools their cycles, so a round that was slow end-to-end moves the
    whole resample the way it moved the measurement.
    """
    rng = random.Random(seed)
    k = len(round_deltas)
    out = []
    for _ in range(ROUNDS_BOOT):
        pooled = [d for r in rng.choices(round_deltas, k=k) for d in r]
        out.append(statistics.median(pooled))
    out.sort()
    return out[int(0.025 * ROUNDS_BOOT)], out[int(0.975 * ROUNDS_BOOT) - 1]


def sign_test_p(n, k):
    """Exact two-sided sign-test p: probability of a split at least as lopsided as k/(n-k)."""
    if n == 0:
        return 1.0

    def binom(nn, ii):
        r = 1
        for j in range(ii):
            r = r * (nn - j) // (j + 1)
        return r

    small = min(k, n - k)
    tail = sum(binom(n, i) for i in range(small + 1)) / (2 ** n) * 2
    return min(1.0, tail)


def report(directory):
    rounds = load(directory)
    if not rounds:
        print(f"{directory}: no paired runs")
        return
    head = next(iter(rounds.values()))["base"]["head"]
    shape = (f"{head.group(1)}x{head.group(2)} draws={head.group(3)} "
             f"cycles={head.group(4)} shape={head.group(5)}") if head else "?"
    print(f"\n{directory}\n  {shape}, {len(rounds)} paired rounds")

    print("   r  base mhz/pct      cand mhz/pct      matched  base med    cand med    delta")
    kept, dropped = [], []
    for r in sorted(rounds):
        b, c = rounds[r]["base"], rounds[r]["cand"]
        matched = (b["dominant"] == c["dominant"] == b["top"] == c["top"]
                   and b["below_top_pct"] == 0.0 and c["below_top_pct"] == 0.0)
        mb, mc = statistics.median(b["cycles"]), statistics.median(c["cycles"])
        print(f"  {r:>2}  {b['dominant']:>4}/{b['below_top_pct']:>5.1f}     "
              f"{c['dominant']:>4}/{c['below_top_pct']:>5.1f}        "
              f"{'yes' if matched else 'no ':>3}    {mb:>9.0f}  {mc:>10.0f}  {mc - mb:>+9.0f}")
        (kept if matched else dropped).append(r)

    for label, sel in (("clock-matched", kept), ("all rounds", sorted(rounds))):
        if not sel:
            print(f"   {label}: none")
            continue
        per_round = [paired(rounds[r]["base"]["cycles"], rounds[r]["cand"]["cycles"]) for r in sel]
        pooled = [d for rd in per_round for d in rd]
        deltas = [statistics.median(rd) for rd in per_round]
        med = statistics.median(pooled)
        lo, hi = cluster_bootstrap(per_round)
        base_meds = [statistics.median(rounds[r]["base"]["cycles"]) for r in sel]
        cand_meds = [statistics.median(rounds[r]["cand"]["cycles"]) for r in sel]
        spread = max(max(base_meds) - min(base_meds), max(cand_meds) - min(cand_meds))
        faster = sum(1 for d in pooled if d < 0)
        slower = sum(1 for d in pooled if d > 0)
        wins = sum(1 for d in deltas if d < 0)
        verdict = ("OUTSIDE the same-side spread" if abs(med) > spread else
                   "inside the same-side spread: no difference")
        base_level = statistics.median([c for r in sel for c in rounds[r]["base"]["cycles"]])
        print(f"   {label} ({len(sel)} rounds, {len(pooled)} cycles): paired median "
              f"{med:+.0f} ns ({100 * med / base_level:+.2f}% of {base_level:.0f} ns) | "
              f"round medians {min(deltas):+.0f}..{max(deltas):+.0f}")
        print(f"      cluster bootstrap 95% CI [{lo:+.0f}, {hi:+.0f}] ns (rounds resampled)"
              f" | same-side spread {spread:.0f} ns -> {verdict}")
        print(f"      cycles faster {faster} / slower {slower}; "
              f"rounds favouring the candidate {wins} of {len(sel)} "
              f"(exact sign test p = {sign_test_p(len(sel), max(wins, len(sel) - wins)):.4f})")
    if dropped:
        print(f"   rounds excluded as clock-mismatched: {dropped}")


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        sys.exit(2)
    for a in args:
        report(a.rstrip("/"))


if __name__ == "__main__":
    main()
