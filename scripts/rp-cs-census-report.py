#!/usr/bin/env python3
"""Report the decoded command stream of the renderpass vehicle (scripts/rp-cs-census.sh).

For one steady-state frame per configuration it answers three questions:

  packets   what the frame is made of, and what the tiled path adds on top of the linear one
  events    which CP_EVENT_WRITE/_WRITE7 events carry the cache work, per mode
  waits     for every full-pipeline wait in the frame, what the packets immediately before
            and after it are - which is how a wait gets attributed to a mechanism instead of
            to "the driver emits too many"

Packet counts are structure, not speed (docs/a740-packet-count-evidence.md): they say what
the CP is instructed to do.  The GPU-time difference between the two modes of the same shape
is measured in results/rp-mode-map.log.

Usage: scripts/rp-cs-census-report.py [results/raw/rp-bench/cs-census]
"""
import os
import re
import sys
from collections import Counter

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

PACKET_RE = re.compile(r"^\s*opcode: (CP_[A-Z0-9_]+)(?: \(\d+\))?(?: \((\d+) dwords\))?")
EVENT_RE = re.compile(r"^\s*event ([A-Z0-9_]+)")
MARKER_RE = re.compile(r"MODE = (RM[67]_[A-Z_]+)")
CELL_RE = re.compile(r"^(?:(.*)-)?(s\d+)-(.+)$")
WAITING = {"CP_WAIT_FOR_IDLE", "CP_WAIT_MEM_WRITES", "CP_WAIT_REG_MEM"}


def split_cell(name):
    """-> (shape, column label).  The shape is what two builds share; the label is what
    distinguishes the columns, so `p52 prefer_gmem` sits next to `base prefer_gmem`."""
    m = CELL_RE.match(name)
    if not m:
        return name, name
    tag, shape, mode = m.groups()
    return shape, ("%s %s" % (tag, mode)) if tag else mode


def parse(path):
    """-> (opcodes, events, wait contexts, markers, dwords per opcode, dwords total)"""
    ops, events, waits, markers = Counter(), Counter(), Counter(), []
    dwp = Counter()
    dwords = 0
    seq = []          # (opcode, event_or_None, marker_or_None)
    for line in open(path, errors="replace"):
        m = PACKET_RE.match(line)
        if m:
            seq.append([m.group(1), None, None])
            ops[m.group(1)] += 1
            n = int(m.group(2) or 0)
            dwp[m.group(1)] = n
            dwords += n
            continue
        m = EVENT_RE.match(line)
        if m and seq:
            seq[-1][1] = m.group(1)
            events["%s %s" % (seq[-1][0], m.group(1))] += 1
            continue
        m = MARKER_RE.search(line)
        if m and seq:
            seq[-1][2] = m.group(1)
            markers.append(m.group(1))

    for i, (op, ev, mk) in enumerate(seq):
        if op not in WAITING:
            continue
        prev = next_notable(seq, i - 1, -1)
        nxt = next_notable(seq, i + 1, +1)
        waits["%s  ->  %s" % (prev, nxt)] += 1
    return ops, events, waits, markers, dwp, dwords


def next_notable(seq, i, step):
    """The next packet that says something: a draw, a marker, an event, an IB."""
    while 0 <= i < len(seq):
        op, ev, mk = seq[i]
        if mk:
            return "SET_MARKER r2d=%s" % mk
        if ev:
            return ev
        if op.startswith("CP_DRAW") or op in ("CP_INDIRECT_BUFFER", "CP_SET_DRAW_STATE",
                                              "CP_WAIT_FOR_MEM_WRITES"):
            return op
        i += step
    return "end of stream"


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        REPO, "results", "raw", "rp-bench", "cs-census")
    if not os.path.isabs(root):
        root = os.path.join(REPO, root)
    cells = sorted(f[:-4] for f in os.listdir(root) if f.endswith(".txt"))
    if not cells:
        sys.exit("no decoded dumps under %s - run scripts/rp-cs-census.sh" % root)

    shapes = {}
    for cell in cells:
        shape, label = split_cell(cell)
        shapes.setdefault(shape, {})[label] = parse(os.path.join(root, cell + ".txt"))

    for shape in sorted(shapes):
        cols = shapes[shape]
        print("=" * 100)
        print("%s - one steady-state frame, decoded command stream" % shape)
        names = sorted(cols)
        keys = sorted({k for n in names for k in cols[n][0]},
                      key=lambda k: -sum(cols[n][0].get(k, 0) for n in names))
        print("%-26s %s" % ("packet", "".join("%18s" % n for n in names)))
        for k in keys[:18]:
            print("%-26s %s" % (k, "".join("%18d" % cols[n][0].get(k, 0) for n in names)))
        print("%-26s %s" % ("packets, total",
                            "".join("%18d" % sum(cols[n][0].values()) for n in names)))
        print("%-26s %s" % ("dwords, total",
                            "".join("%18d" % cols[n][5] for n in names)))

        # The size table is what a packet-count patch is judged on: the candidate removes
        # packets to save command-stream bytes, so the dwords per opcode have to be shown,
        # not just the counts.
        print("\ndwords per packet")
        print("%-26s %s" % ("packet", "".join("%18s" % n for n in names)))
        for k in keys[:18]:
            row = "".join("%18s" % ("-" if k not in cols[n][4] else cols[n][4][k])
                          for n in names)
            print("%-26s %s" % (k, row))

        print("\ncache/pipeline events")
        evs = sorted({k for n in names for k in cols[n][1]},
                     key=lambda k: -sum(cols[n][1].get(k, 0) for n in names))
        print("%-46s %s" % ("event", "".join("%18s" % n for n in names)))
        for k in evs[:14]:
            print("%-46s %s" % (k, "".join("%18d" % cols[n][1].get(k, 0) for n in names)))

        print("\ntile markers (CP_SET_MARKER)")
        for n in names:
            mk = Counter(cols[n][3])
            print("   %-22s %s" % (n, ", ".join("%s x%d" % (k, v) for k, v in mk.most_common())
                                   or "none"))

        print("\nfull-pipeline waits, by the packets they sit between")
        for n in names:
            waits = cols[n][2]
            print("   %s: %d waits" % (n, sum(waits.values())))
            for ctx, c in waits.most_common():
                print("      %3d x  %s" % (c, ctx))
        print()


main()
