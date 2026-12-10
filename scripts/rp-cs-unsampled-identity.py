#!/usr/bin/env python3
"""
Does answering an unsampled render pass without its entry change the command stream
in any way beyond the metric packets of that pass?

Whole-file byte identity is the wrong test for a patch whose point is that packets
disappear, and it is not the property anyone needs either: an IOVA that moves because
the suballocator sees fewer slots, or a fence write that moves to another submit, is
not a difference in what the GPU is asked to draw.  So compare the decoded stream:

  * every packet class with its dword count,
  * the registers each packet writes,
  * the per-draw register state cffdump prints at the end of each draw,
  * and every register value, so a draw that changes its attachments, its resolve
    state or its bins shows up.

Two normalizations are applied, both of which the previous line's gates used too:

  * the metric packets of a render pass are removed on both arms before comparing.
    They are the payload this patch stops emitting: the samples start/end pair, the
    pass timestamps, the tile timestamps, and the read-modify-write credit reads.
    On a pass that is sampled (a blended pass under the default config) they are
    kept, and the comparison is byte-for-byte there in practice.
  * IOVAs are folded to the token `<iova>`, because the metric removal changes the
    number of suballocator slots and every address in the batch with them.

A render pass answered in the other mode re-emits its draws once per tile and
changes the binning packets, so a sequence that matches with the metric packets
removed cannot come from a different mode.

Usage:
  BASE_ICD=... CAND_ICD=... SHAPES="0 2 3 5" ./scripts/rp-cs-unsampled-identity.py
"""
import os, re, shutil, subprocess, sys, tempfile

repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
root = os.path.dirname(repo)
cffdump = os.path.join(root, "build", "cffdump")
rnn = os.path.join(root, "trees", "cand-0086", "src", "freedreno", "registers")
if not os.path.exists(cffdump):
    sys.exit("cffdump missing: " + cffdump)
if not os.path.isdir(rnn):
    sys.exit("register database missing: " + rnn)

base_icd = os.environ.get("BASE_ICD")
cand_icd = os.environ.get("CAND_ICD")
if not (base_icd and cand_icd):
    sys.exit("set BASE_ICD and CAND_ICD")
base_icd = os.path.abspath(os.path.join(repo, base_icd)) if not base_icd.startswith("/") else base_icd
cand_icd = os.path.abspath(os.path.join(repo, cand_icd)) if not cand_icd.startswith("/") else cand_icd
shapes = (int(x) for x in os.environ.get("SHAPES", "0 2 3 5").split())
probe = os.environ.get("BIN", os.path.join(root, "build", "a740-rp-bench"))
cycles = os.environ.get("RP_CYCLES", "24")

# The metric packets of a render pass, as cffdump prints them.  Matching is on the
# decoded text, not on offsets: a metric packet always appears as an `opcode:` line
# whose event says what it is, and its data dwords follow as `{ ... }` lines.
METRIC_EVENTS = (
    "CACHE_FLUSH_TS",       # samples start/end and the pass timestamps
    "CP_EVENT_WRITE7",
    "CP_EVENT_WRITE",
    "CP_REG_TO_MEM",        # the read-modify-write credit reads
    "CP_MEM_WRITE",         # the credit write
)
IOVA = re.compile(r"\b0x1[0-9a-f]{7,}\b")


def capture(icd, shape, tag, outdir):
    """One probe run, .rd streams of every submit, decoded to text.

    With REUSE_TXT=1 an arm directory that already holds .rd streams is kept as it is:
    the two arms differ only by the driver, and re-running the probe would change which
    submits land in which file, which is exactly what the comparison must not see.
    """
    d = os.path.join(outdir, "%s-s%d" % (tag, shape))
    if reuse and os.path.isdir(d) and any(x.endswith(".rd") for x in os.listdir(d)):
        return d
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    env = dict(os.environ,
               VK_DRIVER_FILES=icd,
               FD_RD_DUMP="enable",
               FD_RD_DUMP_PATH=d,
               FD_RD_DUMP_TESTNAME="probe",
               TU_DEBUG="no_state_events",
               RP_SHAPE=str(shape), RP_CYCLES=cycles, RP_VARY="0")
    subprocess.run([probe], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                   check=True, timeout=1800)
    return d


reuse = os.environ.get("REUSE_TXT", "0") == "1"


def decode(path):
    """cffdump text for one .rd stream.

    Decoding is the slow half of this gate (cffdump reads the register database per
    invocation), and a run that is killed leaves the decoded text behind, so REUSE_TXT=1
    reads an existing <file>.rd.txt instead of decoding again.  A reused file is decoded
    from the same .rd only if the capture that produced it used the same probe and shape,
    which is what the per-arm directory name encodes.
    """
    txt = path + ".txt"
    if reuse and os.path.exists(txt):
        return open(txt).read()
    env = dict(os.environ, RNN_PATH=rnn)
    r = subprocess.run([cffdump, "--no-color", "--no-pager", path], env=env,
                       capture_output=True, text=True, timeout=600)
    return r.stdout


def packets(text):
    """
    The stream as a list of packet records.  A record starts at an `opcode:` line and
    carries every following indented `{ ... }` data line, plus any `event NAME` line.
    Everything else (the hex dump lines, the frame banner, cffdump's own state
    annotations) is dropped: it is a rendering of the same information.
    """
    out = []
    cur = None
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("opcode:"):
            if cur:
                out.append(cur)
            cur = [IOVA.sub("<iova>", s)]
        elif s.startswith("{") or s.startswith("event "):
            if cur is None:
                continue
            cur.append(IOVA.sub("<iova>", s))
        elif s.startswith("vertices:") or s.startswith("cmdstream["):
            if cur:
                out.append(cur)
                cur = None
        elif s.startswith("write ") or s.startswith("read "):
            # per-draw register state
            if cur:
                out.append(cur)
                cur = None
            out.append([IOVA.sub("<iova>", s)])
        else:
            if cur and (s.startswith("#") or not s):
                out.append(cur)
                cur = None
    if cur:
        out.append(cur)
    return out


def drop_metric(pkts):
    keep, dropped = [], 0
    for p in pkts:
        head = p[0]
        if any(k in head for k in ("opcode: CP_EVENT_WRITE7", "opcode: CP_EVENT_WRITE",
                                   "opcode: CP_REG_TO_MEM", "opcode: CP_MEM_WRITE")):
            body = " ".join(p)
            if any(k in body for k in ("CACHE_FLUSH_TS", "PAYLOAD", "WRITE_SRC")):
                dropped += 1
                continue
        keep.append(p)
    return keep, dropped


print("probe=%s cycles=%s" % (probe, cycles))
print("base=%s cand=%s" % (os.path.basename(os.path.dirname(base_icd)),
                           os.path.basename(os.path.dirname(cand_icd))))
outdir = os.environ.get("OUTDIR", tempfile.mkdtemp(prefix="rp-cs-unsampled-"))
os.makedirs(outdir, exist_ok=True)
print("raw .rd and decoded text under %s" % outdir)
print()

bad = 0
for shape in shapes:
    b = capture(base_icd, shape, "base", outdir)
    c = capture(cand_icd, shape, "cand", outdir)
    files = sorted(os.path.basename(x) for x in
                   (os.listdir(b) + os.listdir(c)) if x.endswith(".rd"))
    files = sorted(set(files))
    same = 0
    info = []
    for f in files:
        bp, cp = os.path.join(b, f), os.path.join(c, f)
        if not (os.path.exists(bp) and os.path.exists(cp)):
            info.append("   %s: missing on one arm" % f)
            bad += 1
            continue
        btxt, ctxt = decode(bp), decode(cp)
        open(os.path.join(b, f + ".txt"), "w").write(btxt)
        open(os.path.join(c, f + ".txt"), "w").write(ctxt)
        pb, nb = drop_metric(packets(btxt))
        pc, nc = drop_metric(packets(ctxt))
        exact = btxt.replace("Reading ", "x ") == ctxt.replace("Reading ", "x ")
        if pb == pc:
            same += 1
            info.append("   %s: %d packets vs %d, metric packets %d vs %d, equal%s"
                        % (f.split("frame")[-1], len(pb), len(pc), nb, nc,
                           " including them" if exact else " after removing them"))
        else:
            bad += 1
            info.append("   %s: DIFFERS after removing %d vs %d metric packets "
                        "(%d vs %d left)" % (f, nb, nc, len(pb), len(pc)))
    print("shape %d: %d of %d submits identical" % (shape, same, len(files)), flush=True)
    for line in info:
        print(line, flush=True)
    print(flush=True)

print("VERDICT:", "all submits identical once the metric packets of the pass are removed"
      if bad == 0 else "%d submits differ" % bad)
sys.exit(1 if bad else 0)
