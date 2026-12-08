#!/usr/bin/env python3
"""Does a client that builds pipelines from GPL libraries ever let the driver link varyings?

The mechanism (audit IR-2): `tu_link_shaders()` is the only caller of `nir_opt_varyings_bulk`
(`tu_shader.cc:3863`), so a vertex stage's dead outputs can only be removed when the fragment stage is
in the same compile. `tu_pipeline.cc:1890` clones the library NIR and recompiles only when
`VK_PIPELINE_CREATE_2_LINK_TIME_OPTIMIZATION_BIT_EXT` is set; otherwise the link reuses the IR3
binaries each library compiled alone, and nothing removes anything.

A shader dump cannot answer this - it does not record which vertex shader linked with which fragment
shader - so `patches/diag/0038-gpl-link-io-census.patch` prints one line per graphics pipeline create:

    LINKIO state=0xf flags=0x20200100 libs=0 recompiled=1 vs_out=7 fs_in=5 fs_bary=4 fs_comp=9

  state        the GPL state bits the create compiles: 1 VERTEX_INPUT_INTERFACE, 2 PRE_RASTERIZATION,
               4 FRAGMENT_SHADER, 8 FRAGMENT_OUTPUT_INTERFACE. 0xf means a *complete* pipeline:
               turnip derives this from `VkGraphicsPipelineLibraryCreateInfoEXT` and treats a create
               with no GPL info, no library list and no LIBRARY bit as "all subsets"
               (`tu_pipeline.cc:4830-4852`). So state does not distinguish a library from a complete
               pipeline; the LIBRARY bit in `flags` does.
  flags        `VkPipelineCreateFlags2KHR` as passed. 0x100 FAIL_ON_PIPELINE_COMPILE_REQUIRED (the
               cache probe a client does before the real create), 0x400 LINK_TIME_OPTIMIZATION,
               0x800 LIBRARY, 0x800000 RETAIN_LINK_TIME_OPTIMIZATION_INFO.
  libs         how many libraries the create pulled state from (`VkPipelineLibraryCreateInfoKHR`)
  recompiled   1 when NIR was compiled in this create, 0 when the binaries came from a library
  vs_out       output slots the vertex variant ended with
  fs_in        inputs the fragment variant ended with, sysvals included
  fs_bary      of those, the fetched varyings, i.e. the ones that cross the VPC
               (`inputs[j].bary`, `ir3_shader.h:806`)
  fs_comp      those inputs in scalar components (`total_in`)

A line is only printed for a create that reached the end of the builder, so a cache probe that failed
with `PIPELINE_COMPILE_REQUIRED` is absent: every line here is a create that compiled or reused.

The reading:

  - a complete pipeline (no LIBRARY bit) had both stages in front of the pass. Its gap is what the
    pass could not remove, and a gap of 0 or 1 slot means there is nothing there for a link to win.
  - a library create has no counterpart to compare against; what matters is whether any create then
    *links* those libraries without the LTO bit. Those are the rows with libs > 0.
  - if the client never links libraries, IR-2's case does not arise for it, however many libraries it
    creates.

What a gap is worth is priced by IR-2's measurement: 18 extra instructions per vertex across
786 432 vertices measured about 32 ns of a 436 us pass (`results/ir2-varying-dce-cost.log`). A slot is
not an instruction - removing a dead output removes whatever computed it, which may be nothing - so
treat a gap as an upper bound and measure before writing anything.

    TU_DEBUG=link_io_census TU_LINKIO_LOG=<path> VK_DRIVER_FILES=$ICD <the client>
    scripts/gpl-link-census.py <path> [<path> ...]

Env: OUT (report file, default stdout only). The log file is needed for CTS: deqp-vk runs each case in
a subprocess and the driver's stderr never reaches the harness log.
"""

import collections
import os
import re
import sys

OUT = os.environ.get("OUT")

LINE = re.compile(r"LINKIO state=0x([0-9a-f]+) flags=0x([0-9a-f]+) libs=(\d+) "
                  r"recompiled=(\d+) vs_out=(\d+) fs_in=(\d+) fs_bary=(\d+) fs_comp=(\d+)")

LIBRARY = 0x800
LTO = 0x400
RETAIN = 0x800000
CACHE_PROBE = 0x100
STATE_NAMES = {1: "VERTEX_INPUT", 2: "PRE_RAST", 4: "FRAG_SHADER", 8: "FRAG_OUTPUT"}


def state_str(bits):
    names = [v for k, v in STATE_NAMES.items() if bits & k]
    extra = bits & ~0xF
    if extra:
        names.append(f"0x{extra:x}")
    return "+".join(names) or "none"


def parse(paths):
    rows = []
    for path in paths:
        with open(path, errors="replace") as f:
            for line in f:
                m = LINE.search(line)
                if m:
                    rows.append({"state": int(m.group(1), 16), "flags": int(m.group(2), 16),
                                 "libs": int(m.group(3)), "recompiled": int(m.group(4)),
                                 "vs_out": int(m.group(5)), "fs_in": int(m.group(6)),
                                 "fs_bary": int(m.group(7)), "fs_comp": int(m.group(8)),
                                 "path": os.path.basename(path)})
    return rows


def gap(r):
    # 0xffff is the diag's "no such stage in this create"; those rows have no pair to compare.
    if r["vs_out"] == 0xFFFF or r["fs_bary"] == 0xFFFF:
        return None
    return r["vs_out"] - r["fs_bary"]


def stats(say, label, rows):
    g = [x for x in (gap(r) for r in rows) if x is not None]
    if not g:
        say(f"   {label:<32} {len(rows):>5} creates   (no vertex+fragment pair to compare)")
        return
    hist = collections.Counter(g)
    say(f"   {label:<32} {len(g):>5} pairs   gap mean {sum(g) / len(g):+.2f}, max {max(g)}, "
        f"zero-gap {hist[0] / len(g):.0%}")


def main():
    paths = sys.argv[1:]
    if not paths:
        print(__doc__)
        return 1, []
    lines = []

    def say(s=""):
        print(s)
        lines.append(s)

    rows = parse(paths)
    if not rows:
        say("no LINKIO lines: build with patches/diag/0038-gpl-link-io-census.patch, run with "
            "TU_DEBUG=link_io_census and TU_LINKIO_LOG=<path>")
        return 1, lines

    libs = [r for r in rows if r["flags"] & LIBRARY]
    complete = [r for r in rows if not (r["flags"] & LIBRARY)]
    links = [r for r in rows if r["libs"]]

    say("GPL link census: whether the driver ever had to link a producer away from its consumer.")
    say(f"capture: {', '.join(sorted({r['path'] for r in rows}))}")
    say("")
    say(f"   creates                     {len(rows)}")
    say(f"   complete pipelines          {len(complete)}   (no LIBRARY bit: VS and FS in one create)")
    say(f"   library creates             {len(libs)}   ({', '.join(sorted({state_str(r['state']) for r in libs})) or 'none'})")
    say(f"   creates linking libraries   {len(links)}")
    say(f"   of which asked for LTO      {sum(1 for r in links if r['flags'] & LTO)}")
    say("")
    say("What the client asked for. RETAIN means the library keeps the info a later LTO link would use;")
    say("LTO is the bit that makes turnip recompile the library NIR at that link.")
    say(f"   library creates with RETAIN  {sum(1 for r in libs if r['flags'] & RETAIN)} of {len(libs)}")
    say(f"   library creates with LTO     {sum(1 for r in libs if r['flags'] & LTO)} of {len(libs)}")
    say(f"   creates after a cache probe  {sum(1 for r in rows if r['flags'] & CACHE_PROBE)} of {len(rows)}")
    say(f"   recompiled=1 anywhere        {sum(1 for r in rows if r['recompiled'])} of {len(rows)}")
    say("")
    say("gap = vs_out - fs_bary: output slots of the vertex variant the fragment variant does not fetch")
    say("across the VPC. For a complete pipeline the cross-stage pass already ran, so its gap is what")
    say("the pass leaves in on purpose. For a link that reused library binaries the gap is what a")
    say("cross-stage link could address - and it is an upper bound, because a slot is not an")
    say("instruction (results/ir2-varying-dce-cost.log).")
    say("")
    stats(say, "complete pipelines", complete)
    stats(say, "  of which recompiled", [r for r in complete if r["recompiled"]])
    stats(say, "  of which reused binaries", [r for r in complete if not r["recompiled"]])
    stats(say, "library creates", libs)
    stats(say, "creates linking libraries", links)
    say("")
    hist = collections.Counter(r["vs_out"] for r in complete if r["vs_out"] != 0xFFFF)
    say(f"   vertex output slots per complete pipeline: "
        f"{', '.join(f'{k} x{v}' for k, v in sorted(hist.items()))}")
    hb = collections.Counter(r["fs_bary"] for r in complete if r["fs_bary"] != 0xFFFF)
    say(f"   fragment fetched varyings alongside them: "
        f"{', '.join(f'{k} x{v}' for k, v in sorted(hb.items()))}")
    say("")
    top = sorted((r for r in rows if gap(r)), key=lambda r: -gap(r))[:6]
    if top:
        say("   widest gaps:")
        for r in top:
            say(f"     state={state_str(r['state']):<24} libs={r['libs']} "
                f"recompiled={r['recompiled']} LTO={'y' if r['flags'] & LTO else 'n'} "
                f"vs_out={r['vs_out']} fs_bary={r['fs_bary']} fs_comp={r['fs_comp']}")
    return 0, lines


if __name__ == "__main__":
    rc, lines = main()
    if OUT:
        with open(OUT, "w") as f:
            f.write("\n".join(lines) + "\n")
        print(f"wrote {OUT}", file=sys.stderr)
    sys.exit(rc)
