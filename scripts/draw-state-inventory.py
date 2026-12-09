#!/usr/bin/env python3
"""Inventory the CP_SET_DRAW_STATE entries of a decoded frame, per group.

Why: a draw executes every group that is currently enabled, and a group marked DIRTY is
re-executed even when nothing changed since the last draw. The comment that sets the bit
(tu_cmd_buffer.cc:1333-1362) is about descriptors and PROGRAM_CONFIG, and it is set for
HS/DS/GS as well, which for a VS+FS pipeline means the device's empty-stage state. Whether
that is worth anything depends on two numbers no reading gives: how many dwords each group
carries, and how many draws run with it enabled.

Input is a cffdump decode (the text, `cffdump frame.rd > frame.decode`), so this can be run
over a dump taken any time:

    RNN_PATH=<mesa>/src/freedreno/registers cffdump <the largest .rd> > frame.decode
    scripts/draw-state-inventory.py frame.decode

The decoder prints the packet header fields on one line as
`{ COUNT = n | ... | DIRTY | GROUP_ID = NAME }` followed by the IOVA line, which is what is
parsed here.
"""

import re
import sys
from collections import defaultdict

OPCODE_RE = re.compile(r"^\s*opcode: ([A-Z0-9_]+)")
COUNT_RE = re.compile(r"COUNT = (\d+)")
# cffdump prints GROUP_ID as a number on a7xx; the names come from
# enum tu_draw_state_group_id in tu_cmd_buffer.h, which starts at zero.
GROUPS = [
    "PROGRAM_CONFIG", "VS", "VS_BINNING", "HS", "DS", "GS", "GS_BINNING", "VPC",
    "FS", "VB", "CONST", "DESC_SETS", "DESC_SETS_LOAD", "VS_PARAMS", "FS_PARAMS",
    "INPUT_ATTACHMENTS_GMEM", "INPUT_ATTACHMENTS_SYSMEM", "LRZ_AND_DEPTH_PLANE",
    "PRIM_MODE_GMEM", "DYNAMIC",
]
DRAW_RE = re.compile(r"CP_(DRAW_INDX|DRAW_INDX_OFFSET|DRAW_INDEXED_INDIRECT)\b")


def main(paths):
    for path in paths:
        per_group = defaultdict(lambda: [0, 0, 0])  # sets, dwords, dirty sets
        n_draws = 0
        block = []
        cur = None
        last = {}

        def flush():
            if cur != "CP_SET_DRAW_STATE" or not block:
                return
            text = " ".join(block)
            gid = re.search(r"GROUP_ID = ([A-Z0-9_]+|\d+)", text)
            if not gid:
                return
            raw = gid.group(1)
            name = raw if not raw.isdigit() else (
                GROUPS[int(raw)] if int(raw) < len(GROUPS) else raw)
            cnt = COUNT_RE.search(text)
            n = int(cnt.group(1)) if cnt else 0
            row = per_group[name]
            if "DISABLE" in text:
                last.pop(name, None)
                return
            row[0] += 1
            row[1] += n
            row[2] += 1 if "DIRTY" in text else 0
            last[name] = n

        with open(path, "r", errors="replace") as f:
            for line in f:
                m = OPCODE_RE.match(line)
                if m:
                    flush()
                    cur = m.group(1)
                    block = []
                    if DRAW_RE.search(line):
                        n_draws += 1
                    continue
                if "{" in line:
                    block.append(line)
        flush()

        total_exec = sum(last.values())
        print(f"== {path}")
        print(f"   draws: {n_draws}")
        print("   group                          sets  dwords  dirty%  live-at-end-dwords")
        for name, (sets, dw, dirty) in sorted(per_group.items(),
                                              key=lambda kv: -kv[1][1]):
            pct = 100.0 * dirty / sets if sets else 0.0
            live = last.get(name, 0)
            print(f"   {name:<30} {sets:>5}  {dw:>7}  {pct:>5.0f}  {live:>7}")
        print(f"   live payload a draw runs with: {total_exec} dwords "
              f"({total_exec * 4} bytes) of group IBs, plus one indirect fetch per live group "
              f"({len(last)} groups)")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    main(sys.argv[1:])
