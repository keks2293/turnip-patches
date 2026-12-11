#!/usr/bin/env python3
"""Count the events a frame tells the CP to perform, per submit and per frame.

Why: the driver-side counters (scripts/rp-flush-census.sh, the 0027 wfi census) say how many
flush requests the driver turned into waits.  They cannot say what the command processor is
actually told to do, and a wait emitted at one place can be absorbed by a different wait
emitted at another.  The only evidence of the second kind is the decoded command stream, so
this script turns a cffdump decode into the two numbers a pricing decision needs: how many of
each event class appears per frame, and how many appear per draw and per render pass, which is
what says whether a candidate that removes one emission can reach a measurable share of a frame.

The classes are grouped by what they cost, not by opcode name:

  cache-clean     CP_EVENT_WRITE{,7} with a CCU_CLEAN / CCU_INVALIDATE / CACHE_INVALIDATE /
                  CCU_RESOLVE / LRZ_* event - each one is a memory-side round trip
  wait            CP_WAIT_FOR_IDLE, CP_WAIT_REG_MEM, CP_EVENT_WRITE with WRITE/READ*MEMORY
                  (the pipeline bubbles)
  counter-read    CP_REG_TO_MEM, CP_MEM_TO_MEM, CP_MEM_WRITE, CP_REG_TEST, CP_COND_REG_EXEC
                  (the instrumentation the autotuner and the preempt latency code emits)
  draw-state      CP_SET_DRAW_STATE (the group IBs a draw re-fetches)
  draw            CP_DRAW_INDIRECT, CP_DRAW_INDX_OFFSET, CP_DRAW_SO
  pass-markers    CP_SET_MARKER, CP_BINNING/CP_DRAW (the bin/draw phase switches, which is
                  where GMEM load and store traffic appears)
  vis/amble       CP_SET_VISIBILITY_OVERRIDE, CP_SET_AMBLE, CP_AMBLE

Input is the text of a cffdump decode, one or more files.  Frames are separated by the file
boundary (one .rd per submit), so per-frame numbers are per-submit numbers.

    RNN_PATH=<mesa>/src/freedreno/registers cffdump <file>.rd > file.decode
    scripts/cs-packet-census.py [--per-submit] file.decode ...
"""

import re
import sys
from collections import Counter

OPCODE_RE = re.compile(r"opcode: ([A-Z0-9_]+)")
EVENT_RE = re.compile(r"\bEVENT[0-9]* = ([A-Z0-9_]+)")
# cffdump prints the phase as `MODE = RM6_BIN_RENDER_START | USES_GMEM`, and the marker's own
# field is MARKER_MODE, so the value - not the field name - is what identifies a phase.
RBMODE_RE = re.compile(r"\bMODE = (RM6_[A-Z_0-9]+)")
EVENT_OPCODES = ("CP_EVENT_WRITE", "CP_EVENT_WRITE7")

# An event write is priced by what it asks for, not by its opcode: a CCU_RESOLVE and a
# DUMMY_EVENT are both CP_EVENT_WRITE7 and cost very differently.  The event name is the line
# after the opcode line, so the opcode's class is assigned when the event is seen.
EVENT_TO_CLASS = {
    "cache-clean": re.compile(r"^(CCU_(CLEAN|INVALIDATE|RESOLVE|END_RESOLVE)|CACHE_INVALIDATE|LRZ_|ZPASS_DONE)"),
    "wait": re.compile(r"^(WRITE_.*MEMORY|READ_.*MEMORY|CACHE_FLUSH_TS|WAIT_FOR_IDLE)$"),
}

CLASSES = {
    "cache-clean": None,          # filled from the event names, see EVENT_TO_CLASS
    "wait": re.compile(r"^(CP_WAIT_FOR_IDLE|CP_WAIT_REG_MEM)$"),
    "counter-read": re.compile(r"^(CP_REG_TO_MEM|CP_MEM_TO_MEM|CP_MEM_WRITE|CP_REG_TEST|CP_COND_REG_EXEC)$"),
    "draw-state": re.compile(r"^CP_SET_DRAW_STATE$"),
    "draw": re.compile(r"^CP_DRAW_(INDIRECT|INDX_OFFSET|SO)$"),
    "pass-marker": re.compile(r"^CP_SET_MARKER$"),
    "vis-amble": re.compile(r"^(CP_SET_VISIBILITY_OVERRIDE|CP_SET_AMBLE|CP_AMBLE|CP_UNSET_AMBLE)$"),
    "other": None,
}

EVENT_CLASSES = {
    "ccu-clean": re.compile(r"^CCU_(CLEAN|INVALIDATE)"),
    "ccu-resolve": re.compile(r"^CCU_(RESOLVE|END_RESOLVE)"),
    "cache-invalidate": re.compile(r"^CACHE_INVALIDATE"),
    "lrz": re.compile(r"^LRZ_"),
}

CACHE_EVENT_RE = re.compile(r"^(CCU_|CACHE_INVALIDATE|CACHE_CLEAN|LRZ_|ZPASS_DONE)")


def cls_is_cache(ev):
    """Events that touch a cache, so a pair of them in a row is one too many."""
    return bool(CACHE_EVENT_RE.match(ev))


def census(paths, per_submit=False):
    total = Counter()
    events = Counter()
    rbmodes = Counter()
    # Two cache events with no draw between them: the first one's result is overwritten or
    # re-done by the second, which is the only kind of cache event a driver patch can delete
    # without changing what the GPU sees.  Adjacency is counted in stream order.
    adj = Counter()
    for path in paths:
        subs = Counter()
        sub_events = Counter()
        pending = False
        last_event = None
        draws_since_event = 0
        with open(path, errors="replace") as f:
            for line in f:
                m = OPCODE_RE.search(line)
                if m:
                    op = m.group(1)
                    cls = next((name for name, rx in CLASSES.items()
                                if rx and rx.match(op)), "other")
                    subs[cls] += 1
                    subs["op:" + op] += 1
                    pending = op in EVENT_OPCODES
                    if op.startswith("CP_DRAW"):
                        draws_since_event += 1
                    continue
                m = EVENT_RE.search(line)
                if m:
                    ev = m.group(1)
                    for name, rx in EVENT_CLASSES.items():
                        if rx.match(ev):
                            sub_events[name] += 1
                            break
                    else:
                        sub_events["ev:" + ev] += 1
                    if pending:
                        cls = next((name for name, rx in EVENT_TO_CLASS.items()
                                    if rx.match(ev)), "other")
                        subs[cls] += 1
                        pending = False
                    if cls_is_cache(ev):
                        if last_event is not None and draws_since_event == 0:
                            adj[last_event + " -> " + ev] += 1
                        last_event = ev
                        draws_since_event = 0
                    continue
                m = RBMODE_RE.search(line)
                if m:
                    rbmodes["RBMODE=" + m.group(1)] += 1
        for k, v in subs.items():
            total[k] += v
        for k, v in sub_events.items():
            events[k] += v
        if per_submit:
            print(f"== {path}")
            show(subs, sub_events)
            if adj:
                print("   adjacent cache events, no draw between:")
                for k, v in sorted(adj.items(), key=lambda kv: -kv[1]):
                    print(f"      {k:44s} {v}")
            adj.clear()
    if not per_submit:
        print(f"== {len(paths)} submits total")
        show(total, events)
        cache_events = sum(v for k, v in events.items()
                           if k in EVENT_CLASSES or k.startswith("ev:"))
        print(f"\n== cache events: {cache_events}, of which {sum(adj.values())} "
              f"follow another cache event with no draw in between")
        for k, v in sorted(adj.items(), key=lambda kv: -kv[1])[:12]:
            print(f"   {k:44s} {v}")
    print("\n== render-pass phase markers")
    for k, v in sorted(rbmodes.items(), key=lambda kv: -kv[1]):
        print(f"   {k:28s} {v}")

    draws = total["draw"]
    if draws:
        print("\n== per draw")
        for name in ("cache-clean", "wait", "counter-read", "draw-state", "pass-marker",
                     "vis-amble"):
            print(f"   {name:14s} {total[name] / draws:.3f}")
    submits = len(paths)
    print("\n== per submit")
    for name in ("cache-clean", "wait", "counter-read", "draw-state", "draw",
                 "pass-marker", "vis-amble"):
        print(f"   {name:14s} {total[name] / submits:.2f}")


def show(counts, events):
    print("   %-22s %s" % ("class", "count"))
    for name in ("cache-clean", "wait", "counter-read", "draw-state", "draw",
                 "pass-marker", "vis-amble", "other"):
        print(f"   {name:22s} {counts[name]}")
    print("   events:")
    for k, v in sorted(events.items(), key=lambda kv: -kv[1]):
        print(f"      {k:24s} {v}")
    print("   opcodes:")
    for k, v in sorted(((k, v) for k, v in counts.items() if k.startswith("op:")),
                       key=lambda kv: -kv[1])[:14]:
        print(f"      {k[3:]:24s} {v}")


if __name__ == "__main__":
    args = sys.argv[1:]
    per = False
    if args and args[0] == "--per-submit":
        per = True
        args = args[1:]
    if not args:
        print(__doc__)
        sys.exit(1)
    census(args, per_submit=per)
