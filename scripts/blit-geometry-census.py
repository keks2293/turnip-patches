#!/usr/bin/env python3
"""Per-packet shape census of a decoded RD command stream.

Input is cffdump decode text on stdin (one or more .rd files, gz ok).  The
questions this answers come from packet-shaped candidates:

  0022 (unaligned image-to-buffer row batch): the pre-patch fallback emits one
      CP_BLIT per row when the destination VA or pitch is not 64-byte aligned.
      The signature is therefore single-row blits with an unaligned destination,
      and the patched shape is a multi-row blit with the same source.
  0018 (UBWC copy staging): image-to-image copies that stage through a linear
      BO show up as blit pairs through a buffer intermediate; the census counts
      i2i blits and the buffer-intermediate pattern.
  0033/0066/0071 (clear hoist, LRZ): counted as events/opcodes in the histogram
      (LRZ_* events, clear-named opcodes), not as blit geometry.

How the geometry is read
------------------------
The driver programs a blit's geometry with CP_REG_WRITE packets ("write NAME"
plus bare value lines) that precede the CP_BLIT opcode packet; the opcode's own
"register values" section is a state snapshot, not the geometry.  So the census
tracks a global register state from every value line (bare or hex-prefixed) and
snapshots it at each CP_BLIT opcode, then classifies:

  source: TPL1_A2D_SRC_TEXTURE_* present -> image, else buffer
  dest:   RB_A2D_DEST_BUFFER_BASE present -> buffer, else image (if
          TPL1_A2D_DEST_TEXTURE_* present) or unknown
  rows:   GRAS_A2D_DEST_BR.Y - GRAS_A2D_DEST_TL.Y + 1 (destination rows; the
          per-row fallback moves one destination row per blit)
  align:  RB_A2D_DEST_BUFFER_BASE % 64 and RB_A2D_DEST_BUFFER_PITCH % 64
  rotate: GRAS_A2D_BLT_CNTL / RB_A2D_BLT_CNTL ROTATE field

Usage:
  RNN_PATH=<tree>/src/freedreno/registers \
    cffdump --no-color --no-pager <dump>/*.rd | blit-geometry-census.py

The script is a census, not a gate: counts describe what the client asked for,
they never judge legality.
"""

import re
import sys
from collections import Counter

OPCODE_RE = re.compile(r"opcode: ([A-Z0-9_]+)")
EVENT_RE = re.compile(r"EVENT = ([A-Z0-9_]+)")
OP_RE = re.compile(r"\{ OP = ([A-Z0-9_]+) \}")
# Inline register line: optional "+"' / "!" / "?" marker, 8 hex digits of state
# address, then NAME: value.
REG_RE = re.compile(r"^[+!? ]*\s*[0-9a-fA-F]{8}\s+([A-Z0-9_][A-Z0-9_]*):\s*(.*)$")
# Bare register value line under a "write NAME (addr)" packet: tabs, NAME: value.
BARE_REG_RE = re.compile(r"^\t+([A-Z0-9_][A-Z0-9_]*):\s*(.*)$")

# The registers the classification reads, snapshotted at each CP_BLIT opcode.
BLIT_KEYS = (
    "GRAS_A2D_BLT_CNTL", "RB_A2D_BLT_CNTL", "TPL1_A2D_BLT_CNTL",
    "GRAS_A2D_SRC_XMIN", "GRAS_A2D_SRC_XMAX", "GRAS_A2D_SRC_YMIN", "GRAS_A2D_SRC_YMAX",
    "GRAS_A2D_DEST_TL", "GRAS_A2D_DEST_BR",
    "RB_A2D_DEST_BUFFER_INFO", "RB_A2D_DEST_BUFFER_BASE", "RB_A2D_DEST_BUFFER_PITCH",
    "TPL1_A2D_SRC_TEXTURE_INFO", "TPL1_A2D_SRC_TEXTURE_SIZE", "TPL1_A2D_SRC_TEXTURE_BASE",
    "TPL1_A2D_SRC_TEXTURE_PITCH",
    "TPL1_A2D_DEST_TEXTURE_INFO", "TPL1_A2D_DEST_TEXTURE_BASE",
)
DEST_TEX_REGS = ("TPL1_A2D_DEST_TEXTURE_INFO", "TPL1_A2D_DEST_TEXTURE_BASE")


def parse_value(text):
    """'0x100066000' -> int; '{ ROTATE = ROTATE_0 | X = 1 }' -> dict; else str."""
    text = text.strip()
    if text.startswith("{") and text.endswith("}"):
        fields = {}
        for part in text[1:-1].split("|"):
            if "=" not in part:
                continue
            k, v = part.split("=", 1)
            fields[k.strip()] = v.strip()
        return fields
    try:
        return int(text, 0)
    except ValueError:
        return text


class BlitCensus:
    def __init__(self):
        self.opcodes = Counter()
        self.events = Counter()
        self.blit_total = 0
        self.cls = Counter()              # i2b / b2b / i2i / unknown
        self.rows_hist = Counter()        # destination rows per blit, per class
        self.i2b_single_row = 0
        self.i2b_multi_row = 0
        self.i2b_unaligned_va = 0
        self.i2b_unaligned_pitch = 0
        self.i2b_unaligned_either = 0
        self.i2b_rotated = 0
        self.b2b_single_row = 0
        self.b2b_multi_row = 0
        self.i2i_total = 0
        self.examples = {}                # shape key -> first example line

    def finalize_blit(self, regs, op):
        self.blit_total += 1
        src_img = ("TPL1_A2D_SRC_TEXTURE_BASE" in regs
                   or "TPL1_A2D_SRC_TEXTURE_INFO" in regs)
        dst_buf = "RB_A2D_DEST_BUFFER_BASE" in regs
        dst_img = any(r in regs for r in DEST_TEX_REGS)

        if src_img and dst_buf:
            cls = "i2b"
        elif not src_img and dst_buf:
            cls = "b2b"
        elif dst_img:
            cls = "i2i"
        else:
            cls = "unknown"
        self.cls[cls] += 1

        tl = regs.get("GRAS_A2D_DEST_TL")
        br = regs.get("GRAS_A2D_DEST_BR")
        rows = None
        if isinstance(tl, dict) and isinstance(br, dict):
            try:
                rows = int(br.get("Y", 0), 0) - int(tl.get("Y", 0), 0) + 1
            except (ValueError, TypeError):
                rows = None
        if rows is None:
            # fall back to the source rect when the destination rect is absent
            ymin = regs.get("GRAS_A2D_SRC_YMIN")
            ymax = regs.get("GRAS_A2D_SRC_YMAX")
            if isinstance(ymin, int) and isinstance(ymax, int):
                rows = ymax - ymin + 1
        if rows is not None:
            self.rows_hist[(cls, rows if rows <= 8 else (16 if rows <= 16 else 999))] += 1

        rotate = 0
        for r in ("GRAS_A2D_BLT_CNTL", "RB_A2D_BLT_CNTL"):
            v = regs.get(r)
            if isinstance(v, dict) and "ROTATE" in v and v["ROTATE"] != "ROTATE_0":
                rotate = 1

        if cls == "i2b":
            if rows == 1:
                self.i2b_single_row += 1
            elif rows is not None and rows > 1:
                self.i2b_multi_row += 1
            va = regs.get("RB_A2D_DEST_BUFFER_BASE")
            pitch = regs.get("RB_A2D_DEST_BUFFER_PITCH")
            u_va = isinstance(va, int) and va % 64 != 0
            u_p = isinstance(pitch, int) and pitch != 0 and pitch % 64 != 0
            if u_va:
                self.i2b_unaligned_va += 1
            if u_p:
                self.i2b_unaligned_pitch += 1
            if u_va or u_p:
                self.i2b_unaligned_either += 1
            if rotate:
                self.i2b_rotated += 1
            key = (cls, "unaligned" if (u_va or u_p) else "aligned",
                   "rot" if rotate else "norot", "1row" if rows == 1 else "multi")
            if key not in self.examples:
                self.examples[key] = (
                    "op=%s va=%s pitch=%s rows=%s src=(%s,%s,%s,%s)" % (
                        op, hex(va) if isinstance(va, int) else va,
                        pitch, rows,
                        regs.get("GRAS_A2D_SRC_XMIN"), regs.get("GRAS_A2D_SRC_XMAX"),
                        regs.get("GRAS_A2D_SRC_YMIN"), regs.get("GRAS_A2D_SRC_YMAX")))
        elif cls == "b2b":
            if rows == 1:
                self.b2b_single_row += 1
            elif rows is not None and rows > 1:
                self.b2b_multi_row += 1

    def report(self, out=sys.stdout):
        w = out.write
        w("== opcode histogram (top 25) ==\n")
        for name, n in self.opcodes.most_common(25):
            w("  %-28s %d\n" % (name, n))
        w("\n== event histogram (top 20) ==\n")
        for name, n in self.events.most_common(20):
            w("  %-28s %d\n" % (name, n))
        w("\n== CP_BLIT total: %d ==\n" % self.blit_total)
        for cls, n in self.cls.most_common():
            w("  %-8s %d\n" % (cls, n))
        w("\n== i2b geometry ==\n")
        w("  single-row blits:      %d\n" % self.i2b_single_row)
        w("  multi-row blits:       %d\n" % self.i2b_multi_row)
        w("  unaligned dest VA:     %d\n" % self.i2b_unaligned_va)
        w("  unaligned dest pitch:  %d\n" % self.i2b_unaligned_pitch)
        w("  unaligned either:      %d\n" % self.i2b_unaligned_either)
        w("  rotated:               %d\n" % self.i2b_rotated)
        w("  rows histogram (class,rows->count):\n")
        for (cls, rows), n in sorted(self.rows_hist.items()):
            if cls in ("i2b", "b2b", "i2i"):
                w("    %-4s rows<=%-3s %d\n" % (cls, rows, n))
        w("\n== b2b geometry ==\n")
        w("  single-row blits:      %d\n" % self.b2b_single_row)
        w("  multi-row blits:       %d\n" % self.b2b_multi_row)
        w("\n== i2i total: %d ==\n" % self.i2i_total)
        if self.examples:
            w("\n== example blits ==\n")
            for key, ex in sorted(self.examples.items()):
                w("  %s: %s\n" % ("/".join(key), ex))


SCALARS = ("blit_total", "i2b_single_row", "i2b_multi_row",
           "i2b_unaligned_va", "i2b_unaligned_pitch", "i2b_unaligned_either",
           "i2b_rotated", "b2b_single_row", "b2b_multi_row", "i2i_total")


def main():
    json_mode = "--json" in sys.argv[1:]
    c = BlitCensus()
    state = {}
    pending_blit = None       # geometry snapshot, waiting for its OP line
    for line in sys.stdin:
        m = OPCODE_RE.search(line)
        if m:
            op_name = m.group(1)
            c.opcodes[op_name] += 1
            if op_name == "CP_BLIT":
                # the geometry was programmed by the write packets before this
                # opcode; snapshot it now
                pending_blit = {k: state[k] for k in BLIT_KEYS if k in state}
            else:
                pending_blit = None
            continue
        if pending_blit is not None:
            om = OP_RE.search(line)
            if om:
                c.finalize_blit(pending_blit, om.group(1))
                pending_blit = None
                continue
        em = EVENT_RE.search(line)
        if em:
            c.events[em.group(1)] += 1
            continue
        rm = REG_RE.match(line)
        if rm:
            state[rm.group(1)] = parse_value(rm.group(2))
            continue
        rm = BARE_REG_RE.match(line)
        if rm:
            state[rm.group(1)] = parse_value(rm.group(2))
    c.finalize_blit(pending_blit, None) if pending_blit else None
    if json_mode:
        import json
        d = {"opcodes": dict(c.opcodes), "events": dict(c.events),
             "cls": dict(c.cls),
             "rows_hist": {"%s|%s" % (k[0], k[1]): v
                           for k, v in c.rows_hist.items()},
             "examples": {"|".join(k): v for k, v in c.examples.items()}}
        for k in SCALARS:
            d[k] = getattr(c, k)
        json.dump(d, sys.stdout)
    else:
        c.report()


if __name__ == "__main__":
    main()
