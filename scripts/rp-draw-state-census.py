#!/usr/bin/env python3
"""Census of the render pass boundary's draw-state reload, and what a shadow of the loaded groups
would leave out.

Every render pass end calls tu_disable_draw_states(): CP_SET_DRAW_STATE with DISABLE_ALL_GROUPS, 4
dwords. The next draw sees TU_CMD_DIRTY_DRAW_STATE and re-loads what the CP is left without: 30
entries, 91 dwords with the header, with no comparison against what was loaded before the boundary.
A shadow of the loaded groups turns that pair into a diff: the CP keeps the value of any group that
is not listed, so a draw whose groups are already loaded needs no packet, and one where three differ
needs three entries. The question this answers is how big that diff is.

    match    an entry of a reload whose (group, address) equals the value loaded for that group
             before the boundary's disable - what a shadow would not have to emit

If the matching share is near 1 the reload disappears on most boundaries. If it is small the idea is
worth less than the risk of leaving a stale group, and the row closes.

Two things the census has to be careful about, both of them learned the hard way:

  - The reload is 30 of the 32 groups: it leaves out TU_DRAW_STATE_INPUT_ATTACHMENTS_GMEM/SYSMEM
    (groups 15 and 16), because a secondary command buffer has no state IB to restore them. The
    pair is therefore not idempotent, which a probe that duplicated the whole pair found as
    dEQP-VK.multiview.input_attachments.no_queries.1_2_4_8 going Pass -> Fail. This script reports
    those two groups separately: whether they were loaded when the boundary disabled everything,
    and whether the next pass lists them again.
  - The shadow lives in the driver and is per command buffer; the state it describes is per context.
    Within one submit is the optimistic case, and across submits of the same context is what actually
    happens frame after frame. Both are reported: `within` resets the shadow at every dump (every
    submit), `carried` runs it across the dumps in submit order.

Usage:
  scripts/rp-draw-state-census.py DIR [DIR...]      # directories of .rd dumps
  scripts/rp-draw-state-census.py FILE.rd ...       # or files
Env: CFFDUMP, RNN_DIR, CS_OUT (report file; default stdout only)
"""

import collections
import os
import re
import subprocess
import sys

CFFDUMP = os.environ.get("CFFDUMP", "/var/home/armada/opencode/build/cffdump")
REGS = os.environ.get("RNN_DIR", "/var/home/armada/opencode/mesa27-src/src/freedreno/registers")
OUT = os.environ.get("CS_OUT")

RE_PKT = re.compile(r"^\s*opcode: CP_SET_DRAW_STATE \([0-9a-f]+\) \((\d+) dwords?\)")
RE_GROUP = re.compile(r"^\s*\{ COUNT = (\d+) \|(.*)GROUP_ID = (\d+) \}")
RE_ADDR = re.compile(r"^\s*\{ \[0x[0-9a-f]+\]\.ADDR = (0x[0-9a-f]+|\d+) \}")
RE_OTHER = re.compile(r"^\s*opcode: (CP_[A-Z0-9_]+)")

# enum tu_draw_state_group_id, tu_cmd_buffer.h. Gen2 has 32 groups, 19 fixed plus 13 dynamic.
GROUP_NAMES = {
    0: "PROGRAM_CONFIG", 1: "VS", 2: "VS_BINNING", 3: "HS", 4: "DS", 5: "GS",
    6: "GS_BINNING", 7: "VPC", 8: "FS", 9: "VB", 10: "CONST", 11: "DESC_SETS",
    12: "DESC_SETS_LOAD", 13: "VS_PARAMS", 14: "FS_PARAMS",
    15: "INPUT_ATT_GMEM", 16: "INPUT_ATT_SYSMEM",
    17: "LRZ_AND_DEPTH", 18: "PRIM_MODE_GMEM",
}
INPUT_ATT = (15, 16)


def group_name(gid):
    if gid in GROUP_NAMES:
        return GROUP_NAMES[gid]
    if gid >= 19:
        return f"DYNAMIC+{gid - 19}"
    return f"GROUP_{gid}"


def packets(text):
    """Yield (dwords, [ (group_id, addr), ... ] | 'disable') for each CP_SET_DRAW_STATE packet."""
    lines = text.splitlines()
    i = 0
    while i < len(lines):
        m = RE_PKT.match(lines[i])
        if not m:
            i += 1
            continue
        dwords = int(m.group(1))
        entries = []
        disabled = False
        j = i + 1
        pending = None
        while j < len(lines):
            if RE_PKT.match(lines[j]) or RE_OTHER.match(lines[j]):
                break
            g = RE_GROUP.match(lines[j])
            if g:
                if pending is not None:
                    entries.append(pending)
                gid = int(g.group(3))
                disabled = "DISABLE_ALL_GROUPS" in g.group(2)
                pending = (gid, 0) if disabled else (gid, None)
                j += 1
                continue
            a = RE_ADDR.match(lines[j])
            if a and pending is not None and pending[1] is None:
                pending = (pending[0], int(a.group(1), 0))
            j += 1
        if pending is not None:
            entries.append(pending)
        yield dwords, ("disable" if disabled and len(entries) == 1 else entries)
        i = j


def walk(stream, shadow):
    """One stream through the shadow.

    The shadow is the dict of groups the CP would hold if the boundary's DISABLE_ALL_GROUPS had not
    been emitted, which is what the driver would have to keep to make the reload a diff. It is
    therefore NOT cleared at a disable: the exercise is what the disable costs.
    """
    st = collections.Counter()
    per_group = collections.Counter()
    per_group_total = collections.Counter()

    for dwords, body in packets(stream):
        st["draw_state_dwords"] += dwords
        if body == "disable":
            st["disable_packets"] += 1
            for gid in INPUT_ATT:
                if gid in shadow:
                    st["disable_kills_input_att"] += 1
            continue
        is_reload = len(body) >= 25
        matched = 0
        for gid, addr in body:
            name = group_name(gid)
            if is_reload:
                st["reload_entries"] += 1
                per_group_total[name] += 1
                if shadow.get(gid) == addr:
                    matched += 1
                    per_group[name] += 1
                    if gid in INPUT_ATT:
                        st["input_att_matched"] += 1
                elif gid in INPUT_ATT:
                    st["input_att_changed"] += 1
            else:
                st["other_entries"] += 1
            shadow[gid] = addr
        if is_reload:
            st["reload_packets"] += 1
            st["reload_dwords"] += dwords
            st["matching"] += matched
            if matched == len(body):
                st["all_matching_reloads"] += 1
    return st, per_group, per_group_total


def streams(paths):
    out = []
    for p in paths:
        if os.path.isdir(p):
            files = sorted(os.path.join(p, f) for f in os.listdir(p) if f.endswith(".rd"))
            out.append((p.rstrip("/").split("/")[-1], files))
        else:
            out.append((os.path.basename(p), [p]))
    return out


def decode(path):
    r = subprocess.run([CFFDUMP, path], capture_output=True, text=True,
                       env={**os.environ, "RNN_PATH": REGS})
    return r.stdout


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    lines = []

    def say(s=""):
        print(s)
        lines.append(s)

    say("Render pass boundary draw-state census: the share of the 30-group reload that repeats what")
    say("was loaded before the boundary's DISABLE_ALL_GROUPS, which is the share a shadow would drop.")
    say("")
    hdr = (f"{'stream':<26} {'mode':<8} {'dis':>4} {'reloads':>8} {'entries':>8} {'match':>6} "
           f"{'share':>7} {'all-matching':>12} {'reload_dw':>10} {'saveable_dw':>11}")
    say(hdr)
    for label, files in streams(sys.argv[1:]):
        texts = [decode(f) for f in files]
        for mode in ("within", "carried"):
            shadow = {}
            tot = collections.Counter()
            pg = collections.Counter()
            pgt = collections.Counter()
            for t in texts:
                if mode == "within":
                    shadow = {}
                st, g, gt = walk(t, shadow)
                tot += st
                pg += g
                pgt += gt
            share = tot["matching"] / tot["reload_entries"] if tot["reload_entries"] else 0.0
            say(f"{label:<26} {mode:<8} {tot['disable_packets']:>4} {tot['reload_packets']:>8} "
                f"{tot['reload_entries']:>8} {tot['matching']:>6} {share:>6.1%} "
                f"{tot['all_matching_reloads']:>12} {tot['reload_dwords']:>10} "
                f"{tot['matching'] * 3:>11}")
            if mode == "carried" and pgt:
                fixed = [k for k in pgt if not k.startswith("DYNAMIC")]
                dyn = [k for k in pgt if k.startswith("DYNAMIC")]
                fm = sum(pg[k] for k in fixed)
                ft = sum(pgt[k] for k in fixed)
                dm = sum(pg[k] for k in dyn)
                dt = sum(pgt[k] for k in dyn)
                say(f"      fixed groups {fm}/{ft} = {fm / ft:.1%}, "
                    f"dynamic groups {dm}/{dt} = "
                    f"{(dm / dt) if dt else 0:.1%}")
                top = sorted(pgt, key=lambda k: (-pgt[k], k))[:8]
                say("      per group matched/emitted: " +
                    ", ".join(f"{k} {pg[k]}/{pgt[k]}" for k in top))
                say(f"      boundaries that disabled a loaded input-attachment group: "
                    f"{tot['disable_kills_input_att']}, of which the next pass lists it again with a "
                    f"different address: {tot['input_att_relisted_changed']}")
    say("")
    say("saveable_dw = matched entries x 3, the dwords a shadow would not emit; a reload whose every")
    say("entry matches costs nothing at all, header included. The 4-dword disable stays: the two")
    say("input-attachment groups the reload leaves out mean the pair is not idempotent, so a shadow")
    say("has to reload those two as well or keep their loaded state tracked.")
    say("")
    say("The shadow holds the value the last load of a group programmed, and is deliberately not")
    say("cleared at a disable: the question is what the disable costs. An address match is the right")
    say("test for the groups the firmware skips when re-set to the same value, and for the DIRTY ones")
    say("(tu_cs_emit_draw_state: DESC_SETS_LOAD, the shader groups and the writeable ones) the")
    say("firmware re-reads the memory at every draw, so keeping the group loaded picks up an in-place")
    say("change exactly as re-listing it does.")
    if OUT:
        with open(OUT, "w") as f:
            f.write("\n".join(lines) + "\n")
        print(f"wrote {OUT}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
