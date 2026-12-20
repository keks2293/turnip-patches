#!/usr/bin/env python3
"""Count real register writes, opcodes and events in cffdump decodes.

The evidence logs (results/rd-*-counts.log) count what the command stream actually
does: register writes, opcodes and CP events.  cffdump also prints register-state
annotations (" +  00000000 ...") and field expansions; those are not writes and are
excluded here by only counting the indented `write`, `opcode:` and `event` lines.

    scripts/rd-counter.py file.decode [more.decodes...]

With one file it prints one column; with several, one column per file, in order.
"""
import re
import sys
from collections import Counter

WRITE_RE = re.compile(r"^\t\twrite ([A-Z0-9_]+)")
OPCODE_RE = re.compile(r"^\t\topcode: ([A-Z0-9_]+)")
EVENT_RE = re.compile(r"^\t\tevent ([A-Z0-9_]+)")


def count(path):
    c = Counter()
    with open(path, "r", errors="replace") as f:
        for line in f:
            m = WRITE_RE.match(line)
            if m:
                c["write " + m.group(1)] += 1
                continue
            m = OPCODE_RE.match(line)
            if m:
                c["opcode " + m.group(1)] += 1
                continue
            m = EVENT_RE.match(line)
            if m:
                c["event " + m.group(1)] += 1
    return c


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    counters = [count(p) for p in sys.argv[1:]]
    keys = sorted(set().union(*(c.keys() for c in counters)))
    width = max(len(k) for k in keys) + 2
    print("%-*s%s" % (width, "Counter", " ".join("%10s" % p.split("/")[-1]
                                                  for p in sys.argv[1:])))
    for k in keys:
        print("%-*s%s" % (width, k, " ".join("%10d" % c.get(k, 0) for c in counters)))


if __name__ == "__main__":
    main()
