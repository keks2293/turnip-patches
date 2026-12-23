#!/usr/bin/env python3
"""Compare per-arm Vulkan-Samples summaries against base.

Usage: scripts/compare-vksamples.py [--outdir DIR] [--only-changes] arm [arm ...]

Fields in summary-<arm>.tsv: name, rc, seconds, screenshot-sha256-or-dash,
benchmark line, leak-ok-count.  A sample matches when rc, screenshot and
leak marker are identical; elapsed seconds and fps are not compared.

Known non-matches are deliberately called out, not hidden:
  ray_queries                  animates from high_resolution_clock (nondeterministic)
  pipeline_cache/hpp_pipeline   needs a fresh TMPDIR per arm (the arm runner provides it)
"""
import argparse
import csv
import os
import sys

KNOWN = {
    'ray_queries': 'nondeterministic animation (clock driven)',
    'pipeline_cache': 'pipeline_cache.data must come from a fresh TMPDIR per arm',
    'hpp_pipeline_cache': 'pipeline_cache.data must come from a fresh TMPDIR per arm',
}


def load(path):
    data = {}
    with open(path) as f:
        for row in csv.reader(f, delimiter='\t'):
            if len(row) >= 6:
                data[row[0]] = row[1:]
    return data


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--outdir', default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'results', 'vksamples'))
    ap.add_argument('--only-changes', action='store_true')
    ap.add_argument('arms', nargs='+')
    a = ap.parse_args()

    base = load(os.path.join(a.outdir, 'summary-base.tsv'))
    for arm in a.arms:
        path = os.path.join(a.outdir, f'summary-{arm}.tsv')
        cur = load(path)
        diffs = []
        same = 0
        for name, b in base.items():
            c = cur.get(name)
            if c is None:
                diffs.append((name, 'missing', b, None))
            elif b[0] == c[0] and b[2] == c[2] and b[4] == c[4]:
                same += 1
            else:
                diffs.append((name, KNOWN.get(name, 'unexpected'), b, c))
        print(f'=== {arm}: {len(cur)} samples, identical={same}, diffs={len(diffs)}')
        for name, why, b, c in diffs:
            if a.only_changes and name in KNOWN:
                continue
            print(f'  {name}: {why}')
            print(f'    base rc={b[0]} shot={b[2][:12]} leak={b[4]} {b[3]}')
            if c:
                print(f'    {arm} rc={c[0]} shot={c[2][:12]} leak={c[4]} {c[3]}')


if __name__ == '__main__':
    sys.exit(main())
