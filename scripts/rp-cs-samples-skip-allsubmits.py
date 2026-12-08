#!/usr/bin/env python3
"""Decision-equality across a whole run, on the ship candidate's own command streams.

The one-submit census (scripts/rp-cs-samples-skip-census.sh) shows one frame and one packet class.
This takes EVERY submit of a run, both arms, and compares them on a canonical sequence built out
of the decode:

  PKT <class>    every packet in the stream, in order, by class
  REGW <reg>     every register the stream writes, in order
  SUM <reg> <value> <decode>   the per-draw register state cffdump prints at the end

which is the part of a decode that says what the driver asked the GPU to do.  Byte equality of the
raw decode is the wrong test and cost an hour to learn: removing the counter makes the stream
shorter, so the dword count of the cmdstream changes (`357` to `345`), every CS address after the
removal moves (`000000010030a498` to `000000010030a480`), and the counter's own decoded lines
(`write RB_SAMPLE_COUNTER_CNTL (8891)`, `{ ... EVENT = ZPASS_DONE }`, `event ZPASS_DONE`, and its
line in the per-draw register summary) stay behind when only the packet-name line is filtered.
Those are consequences of the removal, not differences in behaviour, and a check that reports them
as differences is not a check.

What the comparison says, in the order the claims need it:

  - the PKT/REGW sequence is equal between the arms once the counter's own blocks are dropped
    (drop mode): nothing else in the stream changed, no draw was re-emitted and no state packet
    moved, which is what a different render mode would do;
  - the SUM lines are equal: the register state the pass is drawn with is identical, so the two
    arms cannot be drawing differently;
  - in keep mode, the counter's blocks are compared too, and the blended shape must be identical
    there - the gate keeps out of a pass that reads its destination, so its counter is programmed
    as before.

Usage:
  scripts/rp-cs-samples-skip-allsubmits.py            # shapes 2, 0 and the shape 3 control
The probes, dumps and decodes are re-run per shape; RD dumps need FD_RD_DUMP support and cffdump.
"""

import os
import re
import shutil
import subprocess
import sys

CFFDUMP = os.environ.get("CFFDUMP", "/var/home/armada/opencode/build/cffdump")
REGS = os.environ.get("RNN_DIR", "/var/home/armada/opencode/mesa27-src/src/freedreno/registers")
ICD = os.environ.get("ICD", "/var/home/armada/opencode/out/cand-0074/freedreno_icd.hostout.json")
BIN = os.environ.get("BIN", "/var/home/armada/opencode/build/a740-rp-bench")
WORK = os.environ.get("WORK", "/tmp/opencode/allsubmits")
OUT = os.environ.get("CS_OUT", "/var/home/armada/opencode/turnip-patches/results/rp-cs-samples-skip-allsubmits.log")

SHAPES = [
    "RP_SHAPE=2 RP_W=320 RP_H=256 RP_DRAWS=16 RP_CYCLES=6",
    "RP_SHAPE=0 RP_W=320 RP_H=256 RP_DRAWS=8 RP_CYCLES=6",
    "RP_SHAPE=3 RP_W=320 RP_H=256 RP_DRAWS=16 RP_CYCLES=6",
]

RE_HINT = re.compile(r"^\s*(opcode: (CP_[A-Z0-9_]+)|write ([A-Z0-9_]+))\b")
RE_SUM = re.compile(r"^\s*[ !+]*([0-9a-f]{8})\s+([A-Z0-9_]+:\s.*)$")
RE_EVENT = re.compile(r"SAMPLE|ZPASS_DONE")
RE_OPS = re.compile(r"^\s*opcode: CP_[A-Z0-9_]+ \([0-9a-f]+\) \((\d+) dwords?\)")


def blocks(text):
    """Split a decode into packet blocks.  A block is a hint line (opcode:/write) plus the operand
    decode lines plus the address-and-dwords line that closes it."""
    cur = []
    for line in text.splitlines():
        if RE_HINT.match(line):
            if cur:
                yield "\n".join(cur)
            cur = [line]
        elif cur:
            cur.append(line)
    if cur:
        yield "\n".join(cur)


def canon(text, drop):
    """Canonical sequence for one decode.  drop=True removes the blocks of the samples counter."""
    out = []
    for b in blocks(text):
        if drop and RE_EVENT.search(b):
            continue
        head = b.splitlines()[0]
        m = RE_HINT.match(head)
        if m.group(2):
            n = RE_OPS.match(head)
            out.append(f"PKT {m.group(2)} {n.group(1) if n else '?'}d")
        else:
            out.append(f"REGW {m.group(3)}")
    for line in text.splitlines():
        m = RE_SUM.match(line)
        if m:
            out.append(f"SUM {m.group(1)} {m.group(2)}")
    return "\n".join(out) + "\n"


def count_events(text):
    return text.count("opcode: CP_EVENT_WRITE7")


def run_shape(shape_env, arm, outdir):
    shutil.rmtree(outdir, ignore_errors=True)
    os.makedirs(outdir)
    env = dict(os.environ)
    for k in ("VK_DRIVER_FILES", "VK_ICD_FILENAMES", "TU_DEBUG", "TU_AUTOTUNE_FLAGS"):
        env.pop(k, None)
    env.update({"VK_DRIVER_FILES": ICD, "VK_ICD_FILENAMES": ICD,
                "FD_RD_DUMP": "enable", "FD_RD_DUMP_PATH": outdir})
    for kv in shape_env.split():
        k, _, v = kv.partition("=")
        env[k] = v
    if arm == "counter":
        env["TU_DEBUG"] = "no_samples_skip"
    subprocess.run([BIN], env=env, cwd=outdir, stdout=open(f"{outdir}/stdout", "w"),
                   stderr=subprocess.STDOUT, check=True)
    decodes = []
    for f in sorted(os.listdir(outdir)):
        if not f.endswith(".rd"):
            continue
        r = subprocess.run([CFFDUMP, os.path.join(outdir, f)], env={**env, "RNN_PATH": REGS},
                           capture_output=True, text=True, check=True)
        decodes.append((f, r.stdout))
    return decodes


def main():
    lines = []

    def say(s=""):
        print(s)
        lines.append(s)

    say("Whole-run decision equality for the samples-metric gate (0074)")
    say(f"  ICD   {ICD}")
    say(f"  probe {BIN}")
    say("")
    for shape_env in SHAPES:
        key = re.sub(r"\D", "", shape_env)
        say(f"=== {shape_env}")
        arms = {arm: run_shape(shape_env, arm, f"{WORK}/{key}-{arm}")
                for arm in ("counter", "skip")}
        n = min(len(arms["counter"]), len(arms["skip"]))
        say(f"  submits: {n}")
        say("  CP_EVENT_WRITE7 per submit   counter: " + " ".join(
            str(count_events(t)) for _, t in arms["counter"][:n]))
        say("  CP_EVENT_WRITE7 per submit   skip:    " + " ".join(
            str(count_events(t)) for _, t in arms["skip"][:n]))
        for mode, label in (("drop", "with the counter removed"),
                            ("keep", "with the counter compared")):
            eq = sum(1 for i in range(n)
                     if canon(arms["counter"][i][1], mode == "drop") ==
                        canon(arms["skip"][i][1], mode == "drop"))
            say(f"  packet + register-state sequence identical {label}: {eq} of {n}")
            if eq < n:
                for i in range(n):
                    a = canon(arms["counter"][i][1], mode == "drop").splitlines()
                    b = canon(arms["skip"][i][1], mode == "drop").splitlines()
                    if a != b:
                        first = next((j for j, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
                        say(f"      submit {i}: first difference at token {first}: "
                            f"{a[first] if first < len(a) else '<end>'} vs "
                            f"{b[first] if first < len(b) else '<end>'}")
                        break
        say("")
    with open(OUT, "w") as f:
        f.write("\n".join(lines) + "\n")
    print(f"wrote {OUT}", file=sys.stderr)


if __name__ == "__main__":
    main()
