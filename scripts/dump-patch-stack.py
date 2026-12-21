#!/usr/bin/env python3
"""Re-export the numbered patch files from a ship line.

    scripts/dump-patch-stack.py <mesa-tree> <base> <patch-dir> <line-ref>

Why a script: the patch files are the release (docs/release.md), and they drift from the
tree silently - 0014 stayed in its 19.11 form while the line carried a different one from
25.11 onwards, and nothing noticed until a rebase compared the two.  Dumping the bodies
from the commits that are actually shipped makes the files and the tree the same fact.

The header of each file has two parts: the commit message above a `---` fold (refreshed
from the commit in the line) and the evidence prose below it (kept as it was: it holds the
reasoning, the measured numbers and the `Relations:` line, which no commit message
carries).  The diff body is replaced by the diff of the commit or the run of commits that
carries that patch in the line, so a re-export after a rebase refreshes the message, prose
fold and hunk context.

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
    ("0004", ["tu: move the mutable format-list predicates to tu_formats"]),
    ("0005", ["tu: keep tiling for mutable format lists with uniform swaps"]),
    ("0006", ["tu: add FD6_UBWC_B8G8R8A8_INT to the compat table"]),
    ("0007", ["tu: add TU_FORCE_PROPS to override driver properties"]),
    ("0009", ["tu: keep tiling for mutable NV12, disable only UBWC"]),
    ("0010", ["tu: do not demote a format list for a single-channel swap difference"]),
    ("0011", ["tu: add R16 and packed-10-bit rows to the UBWC compat table"]),
    ("0012", ["tu: add the _SFLOAT members to the integer UBWC compat classes"]),
    ("0014", ["tu: use the mutable compatibility class when no format list is given"]),
    ("0018", ["tu: reinterpret UBWC-UBWC copies when the storage agrees"]),
    ("0019", ["tu: emit GMEM clear state once per attachment"]),
    ("0020", ["tu: hoist GMEM store sync out of the layer loop"]),
    ("0021", ["tu: hoist GMEM clear resolve-group IDs out of the loops"]),
    ("0022", ["tu: batch unaligned image-to-buffer copies with aligned pitch"]),
    ("0024", ["tu: hoist the GMEM store sync across attachments"]),
    ("0025", ["tu: hoist generic clear resolve state out of the loops"]),
    ("0026", ["tu: hoist generic clear layer setup"]),
    ("0050", ["tu: name the tiled-layout format-independence question"]),
    ("0053", ["tu: charge GMEM for per-tile draw replay in the bandwidth estimator"]),
    ("0056", ["tu: enable the tile-replay bandwidth charge by default"]),
    ("0057", ["tu: credit GMEM only for destination reads kept on-chip"]),
    ("0058", ["tu: enable the RMW credit by default"]),
    ("0059", ["tu: let the bandwidth estimator decide passes with fewer than five draws"]),
    ("0060", ["tu: enable bandwidth decisions for small render passes by default"]),
    ("0048", ["tu: hoist layer-invariant setup out of the MSAA GMEM store loop"]),
    ("0062", ["tu: defer the slow GMEM store CCU clean for multi-layer stores"]),
    ("0064", ["tu: include the image format in mutable format-list queries"]),
    ("0066", ["tu: keep LRZ for the next pass after a partial depth clear"]),
    ("0036", ["tu: hoist copy_buffer() setup out of the region loop"]),
    ("0041", ["tu: hoist invariant blit setup out of the region loop"]),
    ("0037", ["tu: hoist buffer-image copy setup out of the region loops"]),
    ("0068", ["tu: batch multi-region vkCmdCopyImage2 behind one setup"]),
    ("0071", ["tu: remember when an image's LRZ memory has been written"]),
    ("0072", ["tu: only clean the CCU at end of command buffers that dirtied it"]),
    ("0073", ["tu: answer a draw-free render pass without the autotuner"]),
    ("0074", ["tu: drop the samples metric from a pass that cannot earn the credit"]),
    ("0080", ["tu: keep the dynamic framebuffer's tile search"]),
    ("0083", ["tu: share autotune render-pass buffers from one chunk per command buffer"]),
    ("0086", ["tu: answer an unsampled render pass from the model without history"]),
    ("0087", ["tu: pack the pipeline draw-state block at pipeline creation"]),
    ("0089", ["tu: build the pipeline draw-state block in a buffer"]),
    ("0090", ["tu: let the pipeline suballocator cache more than one BO"]),
    ("0091", ["tu: hand secondary command-buffer autotune batches to the queue"]),
    ("0092", ["tu: bound estimator samples while the samples counter is empty"]),
    ("0039", ["tu: hoist invariant LRZ slow-clear setup out of the buffer loop"]),
    ("0047", ["tu: hoist invariant generic image and depth/stencil clear range setup"]),
    ("0069", ["tu: hoist the invariant CP_BLIT store setup out of the layer loop"]),
    ("0093", ["tu: recycle an idle suballocator BO at rollover"]),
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


def header(patch_file, commit_msg, base, date):
    """Put the commit message above a `---` fold and keep the prose below it.

    The cut is at the first line that starts a diff.  The published files are not all in
    one style: some carry `diff --git` and `index` before `--- a/`, some start the diff at
    `--- a/` directly, so both have to be looked for and the earlier one wins.
    """
    text = open(patch_file, encoding="utf-8").read()
    cuts = [i for i in (text.find("\ndiff --git "), text.find("\n--- a/")) if i != -1]
    old_header = text[:min(cuts)] if cuts else text
    old_header = re.sub(r"\nRe-exported against Mesa [^\n]*\n", "\n", old_header)
    lines = old_header.splitlines()
    try:
        fold = next(i for i, l in enumerate(lines) if l.strip() == "---")
        prose = "\n".join(lines[fold + 1:])
    except StopIteration:
        prose = old_header
    prose = prose.strip("\n")
    parts = [commit_msg.strip("\n"), "\n---"]
    if prose:
        parts += ["", prose]
    parts += ["", NOTE.format(base=base, date=date).rstrip("\n")]
    return "\n".join(parts)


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
        msg = git(tree, "log", "-1", "--format=%B", first).rstrip("\n")
        text = header(path, msg, "Mesa 27.0.0-devel " + sha, date) + "\n\n" + body(tree, first, last)
        open(path, "w", encoding="utf-8").write(text)
        stack_list.append(path[len(pdir) + 1:])
        files = len(re.findall(r"^--- a/", text, re.M))
        print("%s  %-11s..%-11s  %d file(s)  %s" % (number, first[:11], last[:11], files, path))

    # The bundle follows this list, not a glob. patches/*.patch is the release set today, but
    # the list is the authority: it is the order the ship commits sit in, it is what a bundle
    # is checked against, and a glob would silently include a candidate dropped into the
    # directory. Candidates live in patches/candidate/, diagnostics in patches/diag/, and the
    # 2026-12-19 audit's retired files in patches/dropped/.
    order = "%s/RELEASE-STACK.txt" % pdir
    with open(order, "w", encoding="utf-8") as f:
        f.write("# The release set, in the order the commits sit in the ship line, onto Mesa\n"
                "# 27.0.0-devel %s\n" % sha)
        f.write("# (%s, line %s). Written by scripts/dump-patch-stack.py; the source bundle\n"
                % (date, git(tree, "rev-parse", "--short", line).strip()))
        f.write("# carries exactly these files. Applying them in sorted file order - the loop in\n"
                "# HOW-TO-APPLY.txt - gives the same tree, and that is the order that is checked.\n")
        f.write("# Everything else is in a subdirectory: patches/candidate/ (measured, in no\n"
                "# release), patches/dropped/ (retired by the 2026-12-19 audit, in no recipe),\n"
                "# patches/waiting-for-mr/ (waiting on an upstream MR, in no recipe),\n"
                "# patches/diag/ (instrumented builds) and patches/armada/ (the image patches).\n"
                "# The map of all of it, with the apply constraint measured on the base, is\n"
                "# patches/INDEX.md.\n")
        for name in stack_list:
            f.write(name + "\n")
    print("%s/RELEASE-STACK.txt  %d entries" % (pdir, len(stack_list)))
    print("\n%d patches re-exported onto %s; apply in this order" % (len(resolved), sha))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
