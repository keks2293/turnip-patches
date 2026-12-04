#!/usr/bin/env python3
"""Structure of CP_SET_DRAW_STATE traffic in a decoded frame (lever 1 of the open list).

    scripts/rp-drawstate-census-report.py results/raw/rp-bench/<dir>/<cell>.txt [...]

`scripts/rp-cs-census-report.py` counts packets; this asks the question that decides whether the
per-draw state traffic is a driver win or a hardware necessity: *which* draw-state groups are
re-loaded, from *where* in the frame, and whether the same state object (group + flags + address)
is loaded again while nothing in between could have invalidated it.

The decoded text is read in order and split into regions by CP_SET_MARKER's render mode
(BIN_VISIBILITY, BIN_RENDER_START..BIN_RENDER_END = one tile, BIN_RESOLVE, DIRECT_RENDER), because
a re-load has a different meaning in each:

* inside one tile, between two draws, with the identical address  -> dirty tracking: the driver
  believes the group is unloaded. Either something really clobbers it (a `CP_SET_MARKER` GMEM
  switch, a CCU event, `DISABLE_ALL_GROUPS`) or the emit path forgets it is loaded;
* once per tile, at the top of the tile -> the per-tile draw re-emission (12.12): the render pass
  replays the draws per tile, so anything the driver does not keep in a persistent group slot is
  replayed too. That traffic is a property of the loop, not of the dirty bits;
* in the binning pass -> the binning IB is a separate command stream in turnip's model, so it
  carries its own copies.

Between two loads of the same group, the "clobber" set is what a re-load would be justified by:
DISABLE_ALL_GROUPS or a group-disable on that id, a render-mode switch (GMEM/SYSMEM state), a
CP_LOAD_STATE6 into the same group slot, or a CP_SET_DRAW_STATE with a different address.
Everything else (draws, CONTEXT_REG_BUNCH, EVENT_WRITE7, WAIT_FOR_IDLE) does not touch the group
table, so a repeat across it is a candidate for deletion.

Output per file: a region table (loads by group and region), then per group the distribution of
repeat distances and how many repeats have no clobber between them.  No claim about time: this is
packet evidence; pricing it needs a gated build (see `scripts/rp-cs-census.sh` for the recipe).
"""
import collections
import re
import sys

OP_RE = re.compile(r"opcode: (CP_[A-Z0-9_]+)")
MODE_RE = re.compile(r"\bMODE = (RM[0-9A-Z_]+)")
GROUP_RE = re.compile(r"\bGROUP_ID = (\d+)")
ADDR_RE = re.compile(r"\bADDR = (0x[0-9a-f]+|\d+)")
DISABLE_RE = re.compile(r"\bDISABLE_ALL_GROUPS\b")
DISABLED_RE = re.compile(r"\bDISABLED_GROUPS?\b")

# The group id is the ordinal of `enum tu_draw_state_group_id` (tu_cmd_buffer.h:24-52):
# tu_cs_emit_draw_state() emits CP_SET_DRAW_STATE__0_GROUP_ID(id) with that enum value,
# so the numbers cffdump prints are those ordinals. The dynamic block runs from
# TU_DRAW_STATE_DYNAMIC and is indexed by `enum tu_dynamic_state` (tu_pipeline.h:22-38).
#
# Cross-checked against a decoded GMEM frame instead of trusted: group 15 carries the
# GMEM enable bit and 16 the SYSMEM one, matching INPUT_ATTACHMENTS_GMEM/SYSMEM, and
# only 1/2 (VS, VS_BINNING) and the *_BINNING pairs show the mask split that
# tu_cs_emit_draw_state's switch gives them.
GROUP_NAMES = {
    0: "program_config",
    1: "vs",
    2: "vs_binning",
    3: "hs",
    4: "ds",
    5: "gs",
    6: "gs_binning",
    7: "vpc",
    8: "fs",
    9: "vb",
    10: "const",
    11: "desc_sets",
    12: "desc_sets_load",
    13: "vs_params",
    14: "fs_params",
    15: "input_att_gmem",
    16: "input_att_sysmem",
    17: "lrz+depth_plane",
    18: "prim_mode_gmem",
    19: "dyn:viewport",
    20: "dyn:scissor",
    21: "dyn:rast",
    22: "dyn:depth_bias",
    23: "dyn:blend_const",
    24: "dyn:ds",
    25: "dyn:rb_depth_cntl",
    26: "dyn:sample_locations",
    27: "dyn:vb_stride",
    28: "dyn:blend",
    29: "dyn:vertex_input",
    30: "dyn:patch_ctrl_points",
    31: "dyn:prim_mode_sysmem/fpsr",
    33: "at_write_rp_hash",
}


def region_of(mode, tile):
    if mode is None:
        return "pre"
    if mode in ("RM6_BIN_RENDER_START", "RM6_BIN_RENDER_END"):
        return "tile"
    if mode == "RM6_BIN_RESOLVE":
        return "resolve"
    if mode == "RM6_DIRECT_RENDER":
        return "direct"
    if "VISIBILITY" in mode:
        return "visibility"
    return mode.lower()


def parse(path):
    """Ordered events: ('state', group, flags, addr) / ('draw',) / ('marker', mode) / ..."""
    events = []
    pending = None  # an opcode line, decorated by the { ... } lines that follow it
    with open(path, errors="replace") as fh:
        for line in fh:
            m = OP_RE.search(line)
            if m:
                if pending:
                    events.append(pending)
                pending = [m.group(1), []]
                continue
            if pending is not None and line.lstrip().startswith("{"):
                pending[1].append(line.strip())
                continue
            if pending:
                events.append(pending)
                pending = None
    if pending:
        events.append(pending)
    return events


def analyse(path):
    events = parse(path)
    mode = None
    tile = -1
    rows = []  # (region, tile, kind, group, key)
    for op, decs in events:
        blob = " ".join(decs)
        if op == "CP_SET_MARKER":
            m = MODE_RE.search(blob)
            mode = m.group(1) if m else mode
            if mode == "RM6_BIN_RENDER_START":
                tile += 1
            elif mode == "RM6_BIN_RENDER_END":
                mode = None
            rows.append((region_of(mode, tile), tile, "marker", None, mode))
            continue
        if op in ("CP_DRAW_INDX_OFFSET", "CP_DRAW_INDX", "CP_DRAW_INDEX", "CP_DRAW_INDX_2"):
            rows.append((region_of(mode, tile), tile, "draw", None, op))
            continue
        if op == "CP_SET_DRAW_STATE":
            # One packet can load several groups: split its decoration on the group boundaries.
            for chunk in re.split(r"(?=\{ [^{}]*GROUP_ID)", blob):
                g = GROUP_RE.search(chunk)
                if not g:
                    continue
                gid = int(g.group(1))
                if DISABLE_RE.search(chunk) or DISABLED_RE.search(chunk):
                    rows.append((region_of(mode, tile), tile, "disable", gid, "disable"))
                    continue
                a = ADDR_RE.search(chunk)
                where = "GMEM" if "GMEM" in chunk else ("SYSMEM" if "SYSMEM" in chunk else "?")
                rows.append((region_of(mode, tile), tile, "load", gid, (where, a.group(1) if a else "?")))
            continue
        if op in ("CP_LOAD_STATE6_FRAG", "CP_LOAD_STATE6_GEOM"):
            rows.append((region_of(mode, tile), tile, "loadstate", None, op))
    return rows


# What may legitimately force a group to be re-loaded between two loads of the same group.
CLOBBERS = {"marker", "disable", "load"}

print(__doc__.splitlines()[0])
for path in sys.argv[1:]:
    print("\n" + "=" * 78)
    print(path)
    rows = analyse(path)
    draws = [r for r in rows if r[2] == "draw"]
    loads = [r for r in rows if r[2] == "load"]
    tiles = len({r[1] for r in rows if r[1] >= 0})
    print("  events %d   draws %d   tile markers %d   SET_DRAW_STATE loads %d"
          % (len(rows), len(draws), tiles, len(loads)))

    by_region = collections.Counter((r[0], r[2]) for r in rows if r[2] in ("load", "draw", "disable"))
    print("\n  region        draws  loads  disables")
    for reg in dict.fromkeys(r[0] for r in rows):
        print("  %-13s %5d  %5d  %5d" % (reg, by_region[(reg, "draw")], by_region[(reg, "load")],
                                         by_region[(reg, "disable")]))

    print("\n  group                loads  distinct addrs  inside-tile  same-addr repeats with no clobber  between draws")
    for gid in sorted({r[3] for r in loads}):
        seq = [r for r in rows if (r[2] in ("load", "disable", "marker", "draw", "loadstate"))]
        mine = [i for i, r in enumerate(seq) if r[2] == "load" and r[3] == gid]
        addrs = {seq[i][4] for i in mine}
        in_tile = sum(1 for i in mine if seq[i][0] == "tile")
        clean = 0
        between_draws = 0
        for a, b in zip(mine, mine[1:]):
            mid = seq[a + 1:b]
            if seq[a][4] == seq[b][4] and not any(r[2] in CLOBBERS and r[3] in (None, gid)
                                                 for r in mid if r[2] != "draw"):
                clean += 1
            if any(r[2] == "draw" for r in mid):
                between_draws += 1
        print("  %-20s %5d  %14d  %12d  %36d  %13d"
              % ("%d %s" % (gid, GROUP_NAMES.get(gid, "?")), len(mine), len(addrs), in_tile,
                 clean, between_draws))

    # The per-tile shape: what one tile's draw sequence looks like, first tile as an example.
    print("\n  first tile's load sequence (group:where:addr-tail), draws as '|':")
    seq = [r for r in rows if r[1] == 0]
    line = []
    for r in seq:
        if r[2] == "draw":
            line.append("|")
        elif r[2] == "load":
            line.append("%d:%s" % (r[3], r[4][1][-5:]))
        elif r[2] == "disable":
            line.append("!%d" % r[3])
        elif r[2] == "marker":
            line.append("<%s>" % r[4])
    out = " ".join(line)
    while out:
        print("    " + out[:150])
        out = out[150:].lstrip()
