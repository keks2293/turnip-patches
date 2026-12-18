#!/usr/bin/env python3
"""Re-export the numbered patch files from a ship line.

    scripts/dump-patch-stack.py <mesa-tree> <base> <patch-dir> <line-ref>

Why a script: the patch files are the release (docs/release.md), and they drift from the
tree silently - 0014 stayed in its 19.11 form while the line carried a different one from
25.11 onwards, and nothing noticed until a rebase compared the two.  Dumping the bodies
from the commits that are actually shipped makes the files and the tree the same fact.

The prose header of each file (everything before its first `--- a/` line) is kept as it
was: it holds the reasoning, the measured numbers and the `Relations:` line, which no
commit message carries.  The diff body is replaced by the diff of the commit or the run of
commits that carries that patch in the line, so a re-export after a rebase refreshes only
the hunk context.

The number -> commit map is the STACK table below, in apply order.  On the current line
each patch is one commit (scripts/apply-patch-stack.sh lays them out that way); the STACK
entry accepts a list of subjects so an older multi-commit export can still be matched.
Every commit of `base..line-ref` must appear in the table; the script refuses to run if
one is missing, because an unnumbered commit is a change no bundle would contain.
"""
import re
import subprocess
import sys

# (number, [commit subjects], oldest first) in the order the files have to be applied.
# The line is laid out from the patch files themselves by scripts/apply-patch-stack.sh,
# one commit per file, so every entry here names that one commit.  Older ship lines
# carried a few of these patches as several commits (0024, 0053); the file still covers
# the whole patch either way.
STACK = [
    ("0004", ["tu: drop the UBWC gate on sparseResidencyImage2D"]),
    ("0005", ["tu: keep tiling for mutable format lists with uniform swaps"]),
    ("0006", ["0006: the FD6_UBWC_B8G8R8A8_INT type in the compat table of freedreno_ubwc.h."]),
    ("0007", ["0007: TU_FORCE_PROPS - force driver properties from an environment variable."]),
    ("0008", ["0008: enable QCTDD12766770 on gen2 and gate generic clear per pass"]),
    ("0009", ["tu: keep tiling for mutable NV12, disable only UBWC"]),
    ("0010", ["tu: do not demote a format list for a single-channel swap difference"]),
    ("0011", ["0011: rows for single-channel 16-bit and packed 10-bit in fd6_ubwc_compat_mode()."]),
    ("0012", ["0012: _SFLOAT members in the integer UBWC compat classes of fd6_ubwc_compat_mode()."]),
    ("0013", ["0013: mark a CCU color clean after buffer->image on A7XX."]),
    ("0014", ["tu: use the mutable compatibility class when no format list is given"]),
    ("0015", ["0015: clear A7XX CCU invalidates already performed by tu_init_hw() from pending."]),
    ("0016", ["0016: use destination image mutability in copy-image swapped-format check."]),
    ("0017", ["0017: use destination image mutability in copy-image UBWC reinterpretation."]),
    ("0018", ["0018: reinterpret UBWC-UBWC copies when the device says the storage agrees."]),
    ("0019", ["0019: emit GMEM clear state once per attachment, not once per clear rectangle."]),
    ("0020", ["0020: hoist GMEM store sync out of the layer loop."]),
    ("0021", ["0021: hoist GMEM clear resolve-group IDs out of the rect/layer loops."]),
    ("0022", ["0022: batch unaligned image-to-buffer copies when the pitch is 64-byte aligned."]),
    ("0023", ["0023: narrow the dirty-state reset after vkCmdExecuteCommands()."]),
    ("0024", ["0024: hoist the GMEM store sync across attachments."]),
    ("0025", ["0025: hoist generic clear resolve IDs, format and write mask."]),
    ("0026", ["0026: hoist generic clear layer setup."]),
    ("0050", ["tu: name the tiled-layout format-independence question"]),
    ("0051", ["tu: keep sparse residency self-consistent"]),
    ("0053", ["Charge GMEM for replaying every draw once per tile (tile_replay autotune flag)"]),
    ("0056", ["mode: turn the tile-replay charge on by default"]),
    ("0057", ["mode: credit GMEM only for the destination reads it keeps off memory"]),
    ("0058", ["mode: turn the RMW credit on by default"]),
    ("0059", ["mode: let the bandwidth estimator decide a render pass of fewer than five draws"]),
    ("0060", ["mode: decide render passes of fewer than five draws by default"]),
    ("0061", ["tile: drop the tile-end wait by default"]),
    ("0048", ["Hoist layer-invariant setup out of the MSAA slow GMEM store loop."]),
    ("0062", ["Defer the slow GMEM store CCU clean for simple multi-layer stores."]),
    ("0064", ["tu: include the image format in mutable format-list queries"]),
    ("0066", ["Keep LRZ for the next renderpass after a depth clear over a partial render area"]),
    ("0036", ["Hoist copy_buffer() setup out of the vkCmdCopyBuffer2() region loop."]),
    ("0041", ["Hoist invariant blit setup out of the multi-region loop."]),
    ("0037", ["Hoist buffer<->image setup out of the multi-region command loops."]),
    ("0068", ["Batch a multi-region vkCmdCopyImage2 behind a single setup."]),
    ("0071", ["turnip: remember that an image's LRZ memory has been written"]),
    ("0072", ["turnip: only clean the CCU at end of a command buffer that could have dirtied it"]),
    ("0073", ["turnip: answer a draw-free render pass without the autotuner"]),
    ("0074", ["turnip: drop the samples metric from a pass that cannot earn the credit"]),
    ("0075", ["tu: do not report an address for a NULL buffer binding"]),
    ("0077", ["tu: handle a NULL image binding without swapchain info"]),
    ("0080", ["turnip: keep the dynamic framebuffer's tile search"]),
    ("0083", ["turnip: take the autotune render-pass buffers from one chunk per command buffer"]),
    ("0086", ["An unsampled render pass answers from the model, without its history"]),
    ("0087", ["A graphics pipeline packs the draw-state block its bind emits"]),
    ("0089", ["The pipeline draw-state block is built in a buffer, not in a command stream"]),
    ("0090", ["candidate: a pipeline pool recycles more than one BO"]),
    ("0091", ["A command buffer that executes a secondary hands its autotune batch to the queue"]),
    ("0092", ["turnip: give the render-mode estimator a bound on samples while its counter is empty"]),
]

NOTE = ("Re-exported against {base} ({date}): the prose above is unchanged, the hunk "
        "context is what the shipped line has on this base.\n")


def git(tree, *args):
    return subprocess.run(["git", "-C", tree, *args], capture_output=True, text=True,
                          check=True).stdout


def commits(tree, base, line):
    """[(sha, subject)] oldest first."""
    out = git(tree, "log", "--reverse", "--format=%H%x09%s", base + ".." + line)
    return [tuple(l.split("\t", 1)) for l in out.splitlines() if l.strip()]


def body(tree, first, last):
    diff = git(tree, "diff", "-U3", first + "^", last)
    kept = [l for l in diff.splitlines()
            if not re.match(r"(diff --git |index |similarity index |rename from |rename to )", l)]
    while kept and not kept[-1]:
        kept.pop()
    return "\n".join(kept) + "\n"


def header(patch_file, base, date):
    """Keep the existing prose, drop the note this script writes, append a fresh one.

    The cut is at the first line that starts a diff.  The published files are not all in
    one style: some carry `diff --git` and `index` before `--- a/`, some start the diff at
    `--- a/` directly, so both have to be looked for and the earlier one wins.
    """
    text = open(patch_file, encoding="utf-8").read()
    cuts = [i for i in (text.find("\ndiff --git "), text.find("\n--- a/")) if i != -1]
    prose = text[:min(cuts)] if cuts else text
    prose = re.sub(r"\nRe-exported against Mesa [^\n]*\n", "\n", prose)
    return prose.rstrip("\n") + "\n\n" + NOTE.format(base=base, date=date)


def main(argv):
    if len(argv) != 5:
        print(__doc__, file=sys.stderr)
        return 2
    tree, base, pdir, line = argv[1:5]
    have = commits(tree, base, line)
    subjects = [s for _, s in have]

    # Resolve every group to a run of consecutive commits.
    resolved, used = [], set()
    for number, pats in STACK:
        idx = []
        for pat in pats:
            hits = [i for i, s in enumerate(subjects) if s.startswith(pat.rstrip("."))]
            if len(hits) != 1:
                print("%s: %r matches %d commits" % (number, pat, len(hits)), file=sys.stderr)
                return 1
            idx.append(hits[0])
        if idx != list(range(idx[0], idx[-1] + 1)):
            print("%s: its commits are not consecutive: %s" % (number, subjects[idx[0]:idx[-1] + 1]),
                  file=sys.stderr)
            return 1
        used.update(idx)
        resolved.append((number, have[idx[0]][0], have[idx[-1]][0], subjects[idx[0]]))

    left = sorted(set(range(len(have))) - used)
    if left:
        print("commits with no patch number in STACK:", file=sys.stderr)
        for i in left:
            print("   ", have[i][0][:11], subjects[i], file=sys.stderr)
        return 1

    date = git(tree, "log", "-1", "--format=%cd", "--date=short", line).strip()
    sha = git(tree, "rev-parse", "--short", base).strip()
    stack_list = []
    for number, first, last, subject in resolved:
        import glob
        matches = glob.glob("%s/%s-*.patch" % (pdir, number))
        if len(matches) != 1:
            print("%s: %d files matching" % (number, len(matches)), file=sys.stderr)
            return 1
        path = matches[0]
        text = header(path, "Mesa 27.0.0-devel " + sha, date) + "\n" + body(tree, first, last)
        open(path, "w", encoding="utf-8").write(text)
        stack_list.append(path[len(pdir) + 1:])
        files = len(re.findall(r"^--- a/", text, re.M))
        print("%s  %-11s..%-11s  %d file(s)  %s" % (number, first[:11], last[:11], files, path))

    # The bundle follows this list, not a glob. patches/*.patch is the release set today, but
    # the list is the authority: it is the order the ship commits sit in, it is what a bundle
    # is checked against, and a glob would silently include a candidate dropped into the
    # directory. Candidates live in patches/candidate/, diagnostics in patches/diag/.
    order = "%s/RELEASE-STACK.txt" % pdir
    with open(order, "w", encoding="utf-8") as f:
        f.write("# The release set, in the order the commits sit in the ship line, onto Mesa\n"
                "# 27.0.0-devel %s\n" % sha)
        f.write("# (%s, line %s). Written by scripts/dump-patch-stack.py; the source bundle\n"
                % (date, git(tree, "rev-parse", "--short", line).strip()))
        f.write("# carries exactly these files. Applying them in sorted file order - the loop in\n"
                "# HOW-TO-APPLY.txt - gives the same tree, and that is the order that is checked.\n")
        f.write("# Everything else is in a subdirectory: patches/candidate/ (measured, in no\n"
                "# release), patches/diag/ (instrumented builds) and patches/armada/ (the image\n"
                "# patches). The map of all of it, with the apply constraint measured on the base,\n"
                "# is patches/INDEX.md.\n")
        for name in stack_list:
            f.write(name + "\n")
    print("%s/RELEASE-STACK.txt  %d entries" % (pdir, len(stack_list)))
    print("\n%d patches re-exported onto %s; apply in this order" % (len(resolved), sha))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
