#!/usr/bin/env python3
"""Count register writes that repeat a value the GPU already has.

Why this exists: reading the driver shows where state is emitted, it does not show
how often the same value is written again with nothing in between that could have
changed it. Those writes are the raw material of a state-hoist patch, and 12.19,
12.26 and 0062 all turned out to be exactly that kind of finding, so the census is
worth running before any new hoist is proposed.

Input is a cffdump decode of a .rd dump, the text form, not the raw file:

    mkdir -p /tmp/opencode/reg-repeat          # FD_RD_DUMP_PATH must exist
    FD_RD_DUMP=full FD_RD_DUMP_PATH=/tmp/opencode/reg-repeat \
      <some bench>
    RNN_PATH=<mesa>/src/freedreno/registers cffdump <the .rd> > frame.decode

Parsing notes, because cffdump's output has two different things that look alike:
  * In-stream register writes appear under a packet as `NAME: 0x..` or `NAME: { .. }`.
  * `write NAME (addr)` lines are the end-of-stream register state, not in-stream
    traffic. They are skipped here, and counting them is the mistake this script
    would otherwise make.
So the parser tracks the enclosing `opcode:` line and only takes field lines that
follow one.

What is reported, per register: how many times it is written, how many of those
writes carry the same decoded value as the previous write of that register, and how
many tile boundaries (`CP_SET_MARKER`) the repeats straddle. A repeat that straddles
markers is written once per tile; a driver could hoist it out of the tile loop or
put it in a save/restore set, if the hardware keeps it across a tile.

A repeat is not automatically removable: skipsaverestore, conditional execution and
CP_SET_DRAW_STATE group semantics all legitimately re-write a register the GPU may
have lost. The census narrows the search, it does not decide.

Usage: reg-repeat-census.py frame.decode [more.decode ...]
"""

import re
import sys
from collections import defaultdict

OPCODE_RE = re.compile(r"^\s*opcode:\s+([A-Z0-9_]+)\s+\(")
# A decoded field: NAME, optional .idx, then ':' and a value or an inline struct.
FIELD_RE = re.compile(r"^\s+([A-Z][A-Z0-9_]*(?:\[[0-9x]+\])?)\s*:\s+(\S.*)$")
# The end-of-stream register state lines, which are not in-stream writes.
STATE_RE = re.compile(r"^\s*write\s+[A-Z0-9_]+\s+\(")


def main(paths):
    for path in paths:
        enc = None
        seq = 0
        last_val = {}
        total = defaultdict(int)
        same = defaultdict(int)
        marker_seq = []
        # For each register, the marker count at its previous write, so a repeat can
        # be labelled per-tile.
        last_marker = {}
        n_markers = 0

        with open(path, "r", errors="replace") as f:
            for line in f:
                if STATE_RE.match(line):
                    continue
                m = OPCODE_RE.match(line)
                if m:
                    enc = m.group(1)
                    if enc == "CP_SET_MARKER":
                        n_markers += 1
                    continue
                if enc is None:
                    continue
                m = FIELD_RE.match(line)
                if not m:
                    continue
                reg, val = m.group(1), m.group(2).strip()
                total[reg] += 1
                if reg in last_val and last_val[reg] == val:
                    same[reg] += 1
                    span = n_markers - last_marker.get(reg, 0)
                    if span > 0 and (reg, val) not in marker_seq:
                        marker_seq.append((reg, val))
                last_val[reg] = val
                last_marker[reg] = n_markers

        print(f"== {path}")
        print(f"   tile markers seen: {n_markers}")
        rows = sorted(total, key=lambda r: (-same[r], -total[r]))
        print("   reg                                    writes  same-value  repeats-per-marker")
        shown = 0
        for reg in rows:
            if same[reg] == 0:
                break
            span = n_markers if n_markers else 1
            print(f"   {reg:<40} {total[reg]:>6}  {same[reg]:>10}  "
                  f"{same[reg] / span:>17.2f}")
            shown += 1
            if shown >= 25:
                break
        tw = sum(total.values())
        ts = sum(same.values())
        print(f"   totals: {tw} decoded register writes, {ts} identical to the "
              f"previous write of that register ({100.0 * ts / max(tw, 1):.1f}%)")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    main(sys.argv[1:])
