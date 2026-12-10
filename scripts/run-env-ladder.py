#!/usr/bin/env python3
"""Ladder of environment-gated arms on ONE library, paired per round.

Every arm is the same binary run with a different environment, so nothing but the
environment differs between neighbours.  A diag library gates pieces of a code
path behind one variable; the ladder runs them in a rotating order and prices each
neighbouring difference, which is the part the gate turns off.

    LIBDIR=out/diag-p76-rpstage \
    ARMS='full:;model:TU_DIAG_RPSTAGE=model;key:TU_DIAG_RPSTAGE=key' \
    ROUNDS=8 KIND=kind=renderpass_draws ./scripts/run-env-ladder.py

An arm is `name` optionally followed by `:KEY=VALUE` pairs separated by `+`.
stderr of every run is kept in $STDERR_DIR/<arm>.log for libraries that report
counters there.
"""
import os
import statistics as st
import subprocess
import sys

WORK = os.environ.get('WORK', '/var/home/armada/opencode')
LIBDIR = os.environ.get('LIBDIR', 'out/diag-p76-rpstage')
BENCH = os.environ.get('BENCH', os.path.join(WORK, 'build/a740-cmd-cost-bench'))
KIND = os.environ.get('KIND', 'kind=renderpass_draws')
ROUNDS = int(os.environ.get('ROUNDS', '8'))
STDERR_DIR = os.environ.get('STDERR_DIR', '/tmp/opencode/ladder-stderr')
CPU = os.environ.get('CPU', '3')

icd = os.path.join(WORK, LIBDIR, 'freedreno_icd.hostout.json')
if not os.path.exists(icd):
    sys.exit('no ICD at %s' % icd)


def parse_arms(spec):
    arms = []
    for item in spec.split(';'):
        if not item:
            continue
        name, _, env = item.partition(':')
        arms.append((name.strip(), [kv for kv in env.split('+') if kv]))
    return arms


ARMS = parse_arms(os.environ.get('ARMS', ''))
if len(ARMS) < 2:
    sys.exit('ARMS needs at least two arms')


def run(name, env_pairs):
    e = dict(os.environ)
    e.pop('VK_DRIVER_FILES', None)
    e.pop('VK_ICD_FILENAMES', None)
    e['VK_DRIVER_FILES'] = icd
    e.setdefault('CCB_ITERS', '2000')
    e.setdefault('CCB_PER_CB', '20')
    e.setdefault('CCB_REPEATS', '9')
    for kv in env_pairs:
        k, _, v = kv.partition('=')
        e[k] = v
    proc = subprocess.run(['taskset', '-c', CPU, BENCH], env=e, capture_output=True, text=True)
    os.makedirs(STDERR_DIR, exist_ok=True)
    with open(os.path.join(STDERR_DIR, '%s.log' % name), 'a') as f:
        f.write(proc.stderr)
    for line in proc.stdout.splitlines():
        if line.startswith(KIND):
            for tok in line.split():
                if tok.startswith('median='):
                    return float(tok[7:])
    raise SystemExit('no %r line in bench output' % KIND)


vals = {name: [] for name, _ in ARMS}
for r in range(ROUNDS):
    order = ARMS if r % 2 == 0 else ARMS[::-1]
    for name, env in order:
        vals[name].append(run(name, env))
    print('round %d: %s' % (r, {n: round(vals[n][-1], 1) for n, _ in ARMS}), flush=True)

print()
for name, _ in ARMS:
    v = vals[name]
    print('%-8s median %8.1f  minmax %6.1f  %s' % (name, st.median(v), max(v) - min(v), [round(x, 1) for x in v]))

print()
for (a, _), (b, _) in zip(ARMS, ARMS[1:]):
    d = [vals[b][i] - vals[a][i] for i in range(ROUNDS)]
    med = st.median(d)
    print('%-7s -> %-7s  med_delta %+8.1f  %d/%d same sign  per-round %s' %
          (a, b, med, sum(1 for x in d if (x < 0) == (med < 0)), len(d), [round(x, 1) for x in d]))
