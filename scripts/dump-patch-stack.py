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

The number -> commit map is the STACK table below, in apply order.  A group of commits is
one patch: 0024 is the hoist plus the follow-up that keeps the sync consistent with GMEM
resolves, 0053 is the charge plus the two commits that set and explain its coefficient.
Every commit of `base..line-ref` must appear in the table; the script refuses to run if
one is missing, because an unnumbered commit is a change no bundle would contain.
"""
import re
import subprocess
import sys

# (number, [commit subjects, oldest first]) in the order the files have to be applied.
STACK = [
    ("0004", ["0004:"]),
    ("0005", ["0005:"]),
    ("0006", ["0006:"]),
    ("0007", ["0007:"]),
    ("0008", ["0008:"]),
    # 0009 returned to the stack on 04.12.2026 after the nv12 bench priced it;
    # its commit carries no "0009:" prefix.
    ("0009", ["NV12 + MUTABLE_FORMAT: do not drop the image to linear"]),
    # 0010's file has no "0010:" prefix on its first line, so it cannot be matched by number.
    ("0010", ["A format list where a single-channel format disagrees"]),
    ("0011", ["0011:"]),
    ("0012", ["0012:"]),
    ("0013", ["0013:"]),
    ("0014", ["0014:"]),
    ("0015", ["turnip: clear A7XX CCU invalidates after init"]),
    ("0016", ["turnip: use dst image mutability in copy-image swap check"]),
    ("0017", ["turnip: use dst image mutability in copy-image UBWC reinterpretation"]),
    ("0018", ["turnip: narrow UBWC-UBWC copy-image staging"]),
    ("0019", ["turnip: emit GMEM clear state once per attachment"]),
    ("0020", ["turnip: hoist GMEM store sync out of the layer loop"]),
    ("0021", ["turnip: hoist GMEM clear resolve IDs out of rect loop"]),
    ("0022", ["turnip: batch unaligned image-to-buffer copies when pitch is aligned"]),
    ("0023", ["turnip: narrow dirty state after secondary command buffers"]),
    ("0024", ["turnip: hoist GMEM store sync across attachments",
              "turnip: keep per-store sync with GMEM resolves"]),
    ("0025", ["turnip: hoist generic clear resolve IDs"]),
    ("0026", ["turnip: hoist generic clear layer setup"]),
    ("0050", ["Name the layout question that ubwc_all_formats_compatible"]),
    ("0051", ["Keep sparse residency self-consistent"]),
    ("0053", ["mode: charge GMEM for replaying every draw once per tile",
              "mode: place the tile-replay coefficient at 2 MiB",
              "mode: fit the tile-replay comment to the measured window"]),
    ("0056", ["mode: turn the tile-replay charge on by default"]),
    ("0057", ["mode: credit GMEM only for the destination reads it keeps off memory"]),
    ("0058", ["mode: turn the RMW credit on by default"]),
    ("0059", ["mode: let the bandwidth estimator decide a render pass"]),
    ("0060", ["mode: decide render passes of fewer than five draws by default"]),
    ("0061", ["tile: drop the tile-end wait by default"]),
    ("0048", ["store: hoist the MSAA slow GMEM store setup out of the layer loop"]),
    ("0062", ["Defer the slow GMEM store CCU clean for simple multi-layer stores."]),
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
