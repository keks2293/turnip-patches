#!/usr/bin/env python3
"""What a vertex shader actually costs when its dead outputs are never linked.

Audit item IR-2 says `nir_opt_varyings_bulk` removes nothing when the producer has
no consumer in the same compile (`nir_opt_varyings.c:6252`) - the depth-only
pipeline case.  That is only worth anything if the dead outputs survive into the
hardware program, where each output component is a register the vertex shader has
to fill before `end`.  This reads the disassembly `IR3_SHADER_DEBUG=disasm,vs`
prints and answers that, per compiled vertex program:

  body    instructions from the first label to `end` - the per-vertex work
  total   all instruction lines of the program
  pad     `nop`s after `end` (padding, not work)
  maxreg  highest r<N> mentioned
  consumer / outputs_written  taken from the NIR info printed for the same compile.
          consumer "None" is IR-2's case B: a pipeline created without a fragment
          stage, so nothing could consume the outputs.

Two vertex shaders with the same source and different consumers are the whole
experiment: the difference in `body` is what a cross-stage removal would take back,
per vertex.

  VK_DRIVER_FILES=... MESA_SHADER_CACHE_DISABLE=1 IR3_SHADER_DEBUG=disasm,vs \
    RP_VARY=0 a740-rp-bench >/dev/null 2> d0.txt
  ... RP_VARY=1 ... 2> d1.txt
  scripts/ir2-vs-cost.py d0.txt d1.txt
"""
import os
import re
import sys

HDR = re.compile(r"Native code for .*?\b(VERT|BVERT|FRAG)\b.*blake3 ([0-9a-f]{8})")
NS = re.compile(r"next_stage: (\S+)")
OW = re.compile(r"outputs_written: (\S+)")
# Where one native program stops and debug output about something else begins.
END_MARKERS = ("dump nir", "------", "shader: ", "MESA_SHADER")


def finish(cur):
    ins = cur["ins"]
    end_at = next((i for i, l in enumerate(ins) if re.match(r"^(@\S+\s+)?end\b", l)), None)
    label_at = next((i for i, l in enumerate(ins) if re.match(r"^l\d+:", l)), None)
    body = len(ins[label_at:end_at]) if label_at is not None and end_at is not None else len(ins)
    pad = sum(1 for l in ins[end_at + 1:] if l.strip() in ("nop", "(sy)nop")) if end_at is not None else 0
    regs = [int(r) for l in ins for r in re.findall(r"\br(\d+)\b", l)]
    return (cur["stage"], cur["hash"], cur["next"], cur["ow"], body, len(ins), pad,
            max(regs) if regs else 0)


def programs(path):
    """Yield (stage, hash, consumer, outputs_written, body, total, pad, maxreg)."""
    last_ns = "unknown"
    last_ow = "unknown"
    cur = None
    for raw in open(path, errors="replace"):
        # Mesa prefixes every stderr line; strip it once so classification below sees
        # what the disassembler printed.
        line = re.sub(r"^MESA: (info|warning): ", "", raw).rstrip()
        m = NS.search(line)
        if m:
            last_ns = m.group(1)
            continue
        m = OW.search(line)
        if m:
            last_ow = m.group(1)
            continue
        m = HDR.search(line)
        if m:
            if cur:
                yield finish(cur)
            cur = {"stage": m.group(1), "hash": m.group(2), "next": last_ns,
                   "ow": last_ow, "ins": []}
            continue
        if cur is None:
            continue
        if line.startswith(END_MARKERS):
            yield finish(cur)
            cur = None
            continue
        if line and not line.startswith((";", "@in(", "@const", " ", "%", "}")):
            cur["ins"].append(line)
    if cur:
        yield finish(cur)


for path in sys.argv[1:]:
    print(f"### {os.path.basename(path)}")
    print(f"{'stage':6} {'hash':10} {'consumer':24} {'outputs_written':16} "
          f"{'body':>5} {'total':>6} {'pad':>4} {'maxreg':>7}")
    for stage, h, ns, ow, body, total, pad, maxreg in programs(path):
        note = "  <-- IR-2 case B: no consumer" if ns == "None" else ""
        print(f"{stage:6} {h:10} {ns:24} {ow:16} {body:>5} {total:>6} {pad:>4} "
              f"{maxreg:>7}{note}")
    print()
