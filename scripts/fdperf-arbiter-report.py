#!/usr/bin/env python3
"""fdperf-arbiter-report.py - the verdicts of tools/fdperf/fdperf.cfg-arbiter and fdperf.cfg-banks.

fdperf-analyze.py answers "how busy is each block". The two cfgs above ask two narrower
questions, and their answers are ratios between counters of one group, not percentages of
the clock, so they get their own report:

  1. against whom is the L2 arbiter stalled?
     STALL_CYCLES_ARBITER (selector 1) says it is stalled. ARBITER_STALL_CYCLES_VBIF (42)
     says how much of that is the arbiter waiting on the DRAM interface. Their ratio is the
     branch: high -> the lever is DRAM round-trips (compression, locality, fewer passes
     reaching DRAM); low -> the lever is request volume, and READ_REQUESTS_TP/VFD say whose.
  2. is the texture stream compressed?
     READ_REQUESTS_TP_UBWC (43) against READ_REQUESTS_TP_NONUBWC (44), plus the UBWC read
     beats (57). On this chip the driver allocates no UBWC metadata for gen2
     (src/freedreno/vulkan/tu_image.cc:1510 returns 0), so 0 compressed requests is the
     expected reading; the run turns that code fact into a measured one, and any non-zero
     number says something else compresses (the kernel display path, a gralloc buffer).
  3. how do requests land in the banks? (cfg-banks)
     A banked L2 delivers its nominal rate only when the banks share the requests, so the
     distribution over BANK_REQ0..7 (19..26) is reported as a share each, with max/min. A
     flat distribution closes the storage side; a skewed one points at the address pattern,
     of which the driver owns the virtual half (IOVA layout, alignment, suballocator
     packing) and not the physical placement.
  4. how much work did LRZ remove? PRIM_KILLED_BY_LRZ over that plus
     VISIBLE_PRIM_AFTER_LRZ, and LRZ's own stall against the L2.

A missing counter is printed as absent, never as 0: a cfg line beyond a group's hardware
budget disappears from the dump silently (docs/fdperf-a7xx.md, "hw budgets"), and a 0 would
read as a measurement.

Usage:
  scripts/fdperf-arbiter-report.py /tmp/opencode/fdperf-arb.txt [--skip 2] [--freq 680]
  scripts/fdperf-arbiter-report.py /tmp/opencode/fdperf-banks.txt

Per-sample values are printed too: a window with a reclaim or a scene change inside it shows
up as a spread, which is how a DIRTY window is caught rather than averaged away.
"""
import argparse
import re
import statistics
import sys

SAMPLE_RE = re.compile(r'^=== sample (\S+) ===$')
LINE_RE = re.compile(r'^([A-Z][A-Z0-9_]+):\s+(\d+)')
HDR_RE = re.compile(r'^# period_ms=(\d+)')


def parse(path):
    """[(t, {name: value})] plus the period in ms."""
    samples, cur, period = [], None, None
    with open(path, errors='replace') as fh:
        for line in fh:
            if (m := HDR_RE.match(line)):
                period = int(m.group(1))
                continue
            if (m := SAMPLE_RE.match(line)):
                cur = {}
                samples.append((float(m.group(1)), cur))
                continue
            if (m := LINE_RE.match(line)) and cur is not None:
                name, value = m.group(1), int(m.group(2))
                cur.setdefault(name, value)   # first occurrence wins, as in fdperf-analyze
    return samples, period


class Report:
    def __init__(self, samples, period, skip, freq_mhz):
        self.rows = samples[skip:]
        self.period_s = period / 1000.0
        self.freq = freq_mhz * 1e6
        self.cycles = self.freq * self.period_s      # core cycles in one window
        self.absent = set()

    def col(self, name):
        vals = [v.get(name) for _, v in self.rows]
        got = [v for v in vals if v is not None]
        if not got:
            self.absent.add(name)
            return None
        return got

    def med(self, name):
        got = self.col(name)
        return statistics.median(got) if got else None

    def spread(self, name):
        got = self.col(name)
        return (min(got), max(got)) if got else (None, None)

    def ratio(self, num, den, label, note=''):
        n, d = self.med(num), self.med(den)
        if n is None or d is None:
            print(f'  {label:<46} n/a ({"missing " + (num if n is None else "")}'
                  f'{" " + den if d is None else ""})'.rstrip())
            return None
        if d == 0:
            print(f'  {label:<46} {"0/0 -> undefined":<46} {note}'.rstrip())
            return None
        v = 100.0 * n / d
        # per-sample ratio spread: a median of a ratio over a window where one counter
        # came from a different scene would otherwise look stable
        per = []
        nv, dv = self.col(num), self.col(den)
        for a, b in zip(nv, dv):
            if a is not None and b:
                per.append(100.0 * a / b)
        lo, hi = (min(per), max(per)) if per else (0.0, 0.0)
        print(f'  {label:<46} {v:>6.1f}%   (per-sample {lo:.1f}..{hi:.1f}%) {note}'.rstrip())
        return v

    def per_s(self, name, label, unit=''):
        v = self.med(name)
        if v is None:
            print(f'  {label:<46} n/a (missing)')
            return None
        lo, hi = self.spread(name)
        print(f'  {label:<46} {v / self.period_s:>12.1f} {unit:<8} '
              f'(per-sample {(lo or 0) / self.period_s:.1f}..{(hi or 0) / self.period_s:.1f})')
        return v / self.period_s


def report_arbiter(rep):
    print('\n== against whom the L2 arbiter stalls (cfg-arbiter)')
    busy = rep.med('PERF_UCHE_BUSY_CYCLES')
    if busy:
        # The UCHE block counts in a 2x domain (docs/fdperf-a7xx.md: the divisor is
        # empirical, 2 x RBBM_UCHE_BUSY, both hitting ~680 MHz), so the raw value reads
        # ~1.78 of the core clock and only the half is a busy percentage.
        print(f'  {"UCHE busy, raw / of core cycles":<46} {busy / rep.cycles:>6.2f} raw'
              f'   = {100.0 * busy / 2 / rep.cycles:.1f}% with the /2 divisor')
    vbif_share = rep.ratio('PERF_UCHE_ARBITER_STALL_CYCLES_VBIF',
                           'PERF_UCHE_STALL_CYCLES_ARBITER',
                           '42 against 1 (the DRAM side of the stall)',
                           '>=1 -> the stall is the DRAM side, not client contention')
    if vbif_share is not None and vbif_share > 100.0:
        print('     (over 100%: the two selectors are not a subset relation, so read it as '
              '"42 is as big as 1 and not smaller", and confirm the direction against '
              'PERF_UCHE_STARVED_CYCLES_VBIF_DECMP below rather than from this division)')
    rep.ratio('PERF_UCHE_STALL_CYCLES_ARBITER', 'PERF_UCHE_BUSY_CYCLES',
              'arbiter stall / UCHE busy (1/0)')
    rep.ratio('PERF_UCHE_STARVED_CYCLES_VBIF_DECMP', 'PERF_UCHE_BUSY_CYCLES',
              'VBIF/DECMP starvation / busy (40/0)')
    rep.ratio('PERF_UCHE_STALL_CYCLES_DECMP', 'PERF_UCHE_BUSY_CYCLES',
              'decompressor stall / UCHE busy (41/0)')
    rep.ratio('PERF_UCHE_VBIF_STALL_WRITE_DATA', 'PERF_UCHE_BUSY_CYCLES',
              'write-data backpressure / busy (33/0)')
    rep.per_s('PERF_UCHE_EVICTS', 'evictions', '/s')
    rep.per_s('PERF_UCHE_READ_REQUESTS_TP', 'TP read requests', '/s')
    rep.per_s('PERF_UCHE_READ_REQUESTS_VFD', 'VFD read requests', '/s')

    print('\n== is the texture stream compressed')
    ub = rep.ratio('PERF_UCHE_READ_REQUESTS_TP_UBWC',
                   'PERF_UCHE_READ_REQUESTS_TP', 'compressed share of TP read requests (43/9)')
    nn = rep.med('PERF_UCHE_READ_REQUESTS_TP_NONUBWC')
    rep.per_s('PERF_UCHE_READ_REQUESTS_TP_NONUBWC', 'TP read requests, uncompressed', '/s')
    rep.per_s('PERF_UCHE_UBWC_READ_BEATS', 'UBWC read beats', '/s')
    if ub == 0.0:
        print('  reading: no compressed texture traffic. Matches the code - '
              'tu_ancillary_row_alloc() returns 0 for gen2, so no image carries UBWC.')
    elif ub is None:
        print('  reading: undetermined, the selectors never fit the 12-counter UCHE budget '
              'before this cfg.')

    print('\n== LRZ in a real scene')
    killed = rep.med('PERF_LRZ_PRIM_KILLED_BY_LRZ')
    visible = rep.med('PERF_LRZ_VISIBLE_PRIM_AFTER_LRZ')
    if killed is not None and visible is not None and (killed + visible):
        print(f'  {"primitives LRZ removed":<46} '
              f'{100.0 * killed / (killed + visible):>6.1f}%   '
              f'(killed {killed / rep.period_s:.0f}/s, surviving '
              f'{visible / rep.period_s:.0f}/s)')
    rep.ratio('PERF_LRZ_STALL_CYCLES_UCHE', 'PERF_LRZ_BUSY_CYCLES',
              'LRZ stall against the L2 / LRZ busy (6/0)')


def report_banks(rep):
    print('\n== where requests land (cfg-banks)')
    busy = rep.med('PERF_UCHE_BUSY_CYCLES')
    if busy:
        print(f'  {"UCHE busy (of core cycles in window)":<46} {100.0 * busy / rep.cycles:>6.1f}%')
    banks = {}
    for i in range(8):
        v = rep.med(f'PERF_UCHE_BANK_REQ{i}')
        if v is not None:
            banks[i] = v
    if banks:
        total = sum(banks.values())
        ideal = total / len(banks)
        print(f'  {"bank":<6}{"req/s":>14}{"share":>9}{"vs even":>10}')
        for i, v in sorted(banks.items()):
            print(f'  {i:<6}{v / self_period(rep):>14.0f}{100.0 * v / total:>8.1f}%'
                  f'{v / ideal:>9.2f}x')
        lo, hi = min(banks.values()), max(banks.values())
        print(f'  {"max/min across banks":<46} {hi / lo:.2f}x   '
              f'({"flat: the storage side is not the wall" if hi / lo < 1.15 else "SKEW: the address pattern is evidence"})')
    rep.per_s('PERF_UCHE_TPH_CONFLICT_CL_CCHE', 'tag-pipeline conflicts, CCHE', '/s')
    rep.per_s('PERF_UCHE_TPH_CONFLICT_CL_OTHER_KAILUA', 'tag-pipeline conflicts, other', '/s')
    rep.per_s('PERF_UCHE_DBANK_CONFLICT_CL_CCHE', 'data-bank conflicts, CCHE', '/s')


def self_period(rep):
    return rep.period_s


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('file')
    ap.add_argument('--skip', type=int, default=2,
                    help='drop the first N samples (the first window of a fresh set is warm-up)')
    ap.add_argument('--freq', type=float, default=680.0, help='core MHz for the cycle domain')
    a = ap.parse_args()

    samples, period = parse(a.file)
    if not samples:
        sys.exit(f'no samples in {a.file}')
    rep = Report(samples, period or 1000, a.skip, a.freq)
    print(f'{a.file}: {len(samples)} samples, window {rep.period_s * 1000:.0f} ms, '
          f'{len(rep.rows)} used after --skip {a.skip}, {a.freq:.0f} MHz')

    names = set()
    for _, v in rep.rows:
        names |= set(v)
    if 'PERF_UCHE_BANK_REQ0' in names:
        report_banks(rep)
    else:
        report_arbiter(rep)

    if rep.absent:
        print('\nabsent from the dump (never print 0 for these): '
              + ', '.join(sorted(rep.absent)))


if __name__ == '__main__':
    main()
