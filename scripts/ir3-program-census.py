#!/usr/bin/env python3
"""What the compiled shader programs of a real client contain, and which compiler ideas that leaves.

Three ideas were put forward for the VKD3D path on the strength of the code alone:

  A. cross-stage varying packing does not happen when VKD3D builds pipelines from GPL libraries, so
     the vertex stage fills VPC slots nothing reads;
  B. the binning vertex program keeps loads and computation that cannot affect gl_Position;
  C. constant-buffer reads that reach the shader as a device address (BDA / load_global) stay global
     loads instead of becoming constant-register reads.

None of the three is answerable from the driver source: each is a claim about what a specific
client's shaders look like after the compiler is finished. This reads the dump that
`IR3_SHADER_DEBUG=disasm,vs,fs` prints and answers them with counts.

Two sections, because the dump has two halves:

  native programs   per `Native code for ... <STAGE> ... blake3 <hash>` block: instructions from the
                    first label to `end` (the per-vertex work, `results/ir2-varying-dce-cost.log`
                    counts the same way), the load instructions by family, and the constant-register
                    reads. `ldg`/`lddf` are loads through an address the shader computed, which is
                    idea C; BVERT is the binning variant, which is idea B.
  shader I/O        per NIR dump: `outputs:` and `inputs:` slot counts and the `VARYING_SLOT_*`
                    locations written and read. VS slots that no FS in the capture reads is what a
                    cross-stage link could in principle remove, which is idea A. A client that
                    compiles pipelines on worker threads interleaves the dumps in the log, so the
                    per-shader attribution is approximate and the slot *histograms* are the part to
                    read; which VS linked with which FS is not in the capture at all.

    VK_DRIVER_FILES=$ICD MESA_SHADER_CACHE_DISABLE=1 IR3_SHADER_DEBUG=disasm,vs,fs \
      <the client> >/dev/null 2> shdis.log
    scripts/ir3-program-census.py shdis.log [shdis2.log ...]

Env: OUT (report file, default stdout only).

Two limits to keep in mind when reading it:

  - Static counts bound the work, they do not total it. One load in a program that runs on 100k
    vertices is 100k loads, and the dump cannot know the vertex count.
  - The capture does not say which VS linked with which FS, so an unread VS slot is an upper bound
    on what a link could remove, not a prize. And whether the final GPL link asked for link-time
    optimization is a driver-side flag: that needs a diag build, not this.

What a saving is worth is a separate question, answered on the deterministic vehicle
(`scripts/run-rp-bench-ab.sh`); `results/ir2-varying-dce-cost.log` prices one per-vertex instruction
at about 32 ns per 786k vertices.
"""

import collections
import os
import re
import sys

OUT = os.environ.get("OUT")

NATIVE = re.compile(r"Native code for (.*?)\b(BVERT|TESSEVERT|VERT|TESC|TESS|GEOM|FRAG|COMP|CL"
                    r"|MESH|TASK)\b.*blake3 ([0-9a-f]{8})")
NIR_SHADER = re.compile(r"^shader: MESA_SHADER_(\w+)")
NIR_NAME = re.compile(r"^name: (.*)$")
NIR_SLOTS = re.compile(r"^(inputs|outputs): (\d+)$")
NIR_IO = re.compile(r"@(store_output|load_input) .*io location=([A-Z_0-9]+) slots=(\d+)")
# The NIR info dump is keyed by the source hash, which is the first word of the native header's.
NIR_SOURCE = re.compile(r"^source_blake3: \{0x([0-9a-f]+),")
MESA_PREFIX = re.compile(r"^MESA: (info|warning|debug): ")

GLOBAL_LOADS = ("ldg", "lddf")
LOAD_FAMILIES = ("lddf", "ldg", "ldci", "ldcu", "ldc", "ldib", "ldb", "lduf")


def strip(line):
    return MESA_PREFIX.sub("", line).rstrip()


def is_code(line):
    """A disassembly instruction line, as opposed to the metadata and NIR around it."""
    if not line or line[0] in ";{}/-":
        return False
    if line.startswith(("shader:", "name:", "impl ", "decl_", "inputs:", "outputs:", "source_",
                        "next_stage", "outputs_written", "system_values", "bit_sizes", "flrp",
                        "io_lowered", "internal", "num_", "offsets", "ubo_state", "api_",
                        "min_subgroup", "max_subgroup", "temp ", "%")):
        return False
    return bool(re.match(r"^(@\S+\s+)?\(?[a-z][a-z0-9]*\b", line))


def opcode(line):
    line = re.sub(r"^@\S+(\s+|\+)", "", line)
    return line.split()[0].split(".")[0].split("#")[0] if line.split() else ""


def load_family(mn):
    for fam in LOAD_FAMILIES:
        if mn == fam or mn.startswith(fam + "."):
            return fam
    return None


def parse(paths):
    """Returns (native programs, NIR shader records)."""
    progs, nirs = [], []
    cur, nir = None, None

    def close():
        nonlocal cur
        if cur:
            progs.append(cur)
        cur = None

    def close_nir():
        nonlocal nir
        if nir:
            nirs.append(nir)
        nir = None

    for path in paths:
        for raw in open(path, errors="replace"):
            line = strip(raw)
            if not line:
                continue
            if line.startswith("------"):
                # The dump separates programs with a rule line. Without closing here the next
                # shader's intrinsics land in the previous record: 196 of 2908 vertex records
                # in the RE4 capture picked up fragment stores that way.
                close_nir()
                continue
            m = NATIVE.search(line)
            if m:
                close_nir()
                close()
                cur = {"stage": m.group(2), "hash": m.group(3), "name": m.group(1).strip(),
                       "ins": [], "file": os.path.basename(path)}
                continue
            m = NIR_SHADER.match(line)
            if m:
                close()
                close_nir()
                nir = {"stage": m.group(1), "name": "", "src": "", "ins_slots": 0, "outs_slots": 0,
                       "wrote": set(), "read": set(), "file": os.path.basename(path)}
                continue
            if cur is not None:
                if is_code(line):
                    cur["ins"].append(line)
                continue
            if nir is not None:
                m = NIR_NAME.match(line)
                if m and not nir["name"]:
                    nir["name"] = m.group(1)
                    continue
                m = NIR_SOURCE.match(line)
                if m and not nir["src"]:
                    nir["src"] = m.group(1)
                    continue
                m = NIR_SLOTS.match(line)
                if m:
                    nir["ins_slots" if m.group(1) == "inputs" else "outs_slots"] = int(m.group(2))
                    continue
                m = NIR_IO.search(line)
                if m:
                    nir["wrote" if m.group(1) == "store_output" else "read"].add(m.group(2))
    close()
    close_nir()
    return progs, nirs


def analyse_native(p):
    ins = p["ins"]
    end_at = next((i for i, l in enumerate(ins) if re.match(r"^(@\S+\s+)?end\b", l)), None)
    label_at = next((i for i, l in enumerate(ins) if re.match(r"^l\d+:", l)), None)
    body = ins[label_at:end_at + 1] if label_at is not None and end_at is not None else ins
    loads = collections.Counter()
    for l in ins:                       # loads count across the whole program: the prologue loads
        fam = load_family(opcode(l))    # constants into the preamble and run once per draw
        if fam:
            loads[fam] += 1
    consts = sum(len(re.findall(r"\bc\[|\bc<|\bc\d+\.", l)) for l in body)
    p["body"] = len(body)
    p["prologue"] = len(ins[:label_at]) if label_at is not None else 0
    p["loads"] = loads
    p["global_loads"] = sum(loads[f] for f in GLOBAL_LOADS)
    p["consts"] = consts
    return p


def main():
    paths = sys.argv[1:]
    if not paths:
        print(__doc__)
        return 1
    lines = []

    def say(s=""):
        print(s)
        lines.append(s)

    raw_progs, raw_nirs = parse(paths)
    progs = [analyse_native(p) for p in raw_progs]
    # The NIR half is dumped once per pass that asks for it, so the same shader appears many times.
    # Counting it per dump would weight a shader by how many passes printed it.
    seen = set()
    nirs = []
    for n in raw_nirs:
        k = (n["stage"], n["name"], n["src"], n["ins_slots"], n["outs_slots"],
             frozenset(n["wrote"]), frozenset(n["read"]))
        if k not in seen:
            seen.add(k)
            nirs.append(n)
    if not progs and not nirs:
        say("nothing parsed: needs IR3_SHADER_DEBUG=disasm and MESA_SHADER_CACHE_DISABLE=1, or the")
        say("shaders came from the disk cache and were never compiled in this run.")
        return 1

    say("Shader program census: what the compiler leaves in a real client's programs.")
    say(f"capture: {', '.join(os.path.basename(p) for p in paths)}")
    say("")
    say(f"{'stage':<10} {'progs':>6} {'body':>6} {'max':>5} {'prol':>6} {'ldg/lddf':>9} "
        f"{'progs w ldg':>12} {'ldc':>5} {'ldib':>5} {'const rd':>9}")
    by_stage = collections.defaultdict(list)
    for p in progs:
        by_stage[p["stage"]].append(p)
    for stage in sorted(by_stage, key=lambda s: -len(by_stage[s])):
        ps = by_stage[stage]
        n = len(ps)
        say(f"{stage:<10} {n:>6} {sum(p['body'] for p in ps) / n:>6.0f} "
            f"{max(p['body'] for p in ps):>5} {sum(p['prologue'] for p in ps) / n:>6.1f} "
            f"{sum(p['global_loads'] for p in ps):>9} "
            f"{sum(1 for p in ps if p['global_loads']):>12} "
            f"{sum(p['loads']['ldc'] for p in ps):>5} {sum(p['loads']['ldib'] for p in ps):>5} "
            f"{sum(p['consts'] for p in ps):>9}")
    say("")

    vs = by_stage.get("VERT", [])
    bv = by_stage.get("BVERT", [])
    fs = by_stage.get("FRAG", [])
    say("B. The binning program: a clean one computes gl_Position and nothing else, so any load in a")
    say("   BVERT, or a body near the VERT's own, is the residue that idea is about.")
    if bv:
        say(f"   {len(bv)} BVERT programs; mean body "
            f"{sum(p['body'] for p in bv) / len(bv):.0f} against VERT "
            f"{sum(p['body'] for p in vs) / len(vs):.0f}" if vs else
            f"   {len(bv)} BVERT programs")
        say(f"   with any load: {sum(1 for p in bv if any(p['loads'].values()))}; "
            f"global loads: {sum(p['global_loads'] for p in bv)}; "
            f"const reads: {sum(p['consts'] for p in bv)}")
    else:
        say("   no BVERT program in the capture: nothing for that idea to remove in this client.")
    say("")
    say("C. Global loads in the vertex stage: a read through an address the shader computed cannot")
    say("   live in a constant register, so this is the ceiling of the BDA idea.")
    if vs:
        say(f"   VS programs with a global load: {sum(1 for p in vs if p['global_loads'])} of {len(vs)}")
        for p in sorted(vs, key=lambda p: -p["global_loads"])[:6]:
            if p["global_loads"]:
                say(f"     {p['hash']} ldg {p['global_loads']:>3}  ldc {p['loads']['ldc']:>3}  "
                    f"body {p['body']:>4}  {p['name'][:44]}")
        say(f"   VS const-register reads in the per-vertex body: "
            f"{sum(p['consts'] for p in vs)} total, "
            f"{sum(p['consts'] for p in vs) / len(vs):.1f} per program")
    else:
        say("   no VERT program in the capture.")
    say("")
    say("A. Varyings: slot counts from the NIR dumps. The capture does not say which VS links with")
    say("   which FS, and a client that compiles on worker threads interleaves the dumps, so read the")
    say("   histograms; the per-shader unread list is not trustworthy enough to plan a patch on.")
    nv = [n for n in nirs if n["stage"] == "VERTEX"]
    nf = [n for n in nirs if n["stage"] == "FRAGMENT"]
    if nv:
        hist = collections.Counter(n["outs_slots"] for n in nv)
        say(f"   {len(nv)} distinct vertex shaders "
            f"(from {sum(1 for n in raw_nirs if n['stage'] == 'VERTEX')} NIR dumps), "
            f"output slots per shader: " +
            ", ".join(f"{k} slots x{hist[k]}" for k in sorted(hist)))
        wrote = collections.Counter()
        for n in nv:
            wrote.update(n["wrote"])
        read = collections.Counter()
        for n in nf:
            read.update(n["read"])
        unread = sorted(k for k in wrote if k not in read)
        say(f"   VARYING_SLOT_* written by some VS: {len(wrote)}, read by some FS: "
            f"{len(set(wrote) & set(read))}, unread: {unread if unread else 'none'}")
        say(f"   {len(nf)} fragment shaders, input slots per shader: " +
            ", ".join(f"{k} slots x{c}" for k, c in sorted(
                collections.Counter(n["ins_slots"] for n in nf).items())))
    else:
        say("   no NIR dumps in the capture (only the native half was printed).")
    say("")
    say("Read the header of this script for what these numbers do and do not decide. The GPU price of")
    say("a per-vertex instruction is in results/ir2-varying-dce-cost.log; whether any saving is")
    say("resolvable is what scripts/run-rp-bench-ab.sh answers.")
    if OUT:
        with open(OUT, "w") as f:
            f.write("\n".join(lines) + "\n")
        print(f"wrote {OUT}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
