#!/usr/bin/env python3
"""Say whether a rebased line still changes what the old line changed.

    scripts/line-delta-equivalence.py <mesa-tree> <old-base>:<old-head> <new-base>:<new-head>

A rebase is done when the new line's diff against its base says the same thing as the old
line's diff against its base - not when it compiles.  Line numbers, hunk counts and context
all move with upstream and mean nothing; the content of the added and removed lines is what
carries our change, so this compares those, per file, as multisets.

Reported per file:
  same         the added and removed content lines are identical;
  moved        the same lines, some of them in a different hunk (order differs);
  differs      content differs - the file is printed with the lines only one side has;
  only-old / only-new  a file one side does not touch at all.

`--expect-only-old PATTERN` / `--expect-only-new PATTERN` (repeatable) mark files whose
absence on one side is intended, e.g. an armada-only patch that a release line does not
carry, or a diagnostic that only the measurement branch has.  Those files are reported as
`expected` instead of being noise, which is what makes the exit code usable in a script:
non-zero means at least one file differs unexpectedly.
"""
import argparse
import collections
import re
import subprocess
import sys


def git(tree, *args):
    return subprocess.run(["git", "-C", tree, *args], capture_output=True, text=True,
                          check=True).stdout


def delta(tree, base, head):
    """{file: (Counter(added), Counter(removed))} for `git diff base..head`."""
    out = git(tree, "diff", "--no-color", base + ".." + head)
    files = {}
    cur = None
    for line in out.splitlines():
        if line.startswith("diff --git "):
            cur = line.split(" b/")[-1]
            files[cur] = [collections.Counter(), collections.Counter()]
        elif cur and (line.startswith("+") and not line.startswith("+++")):
            files[cur][0][line[1:]] += 1
        elif cur and (line.startswith("-") and not line.startswith("---")):
            files[cur][1][line[1:]] += 1
    return files


def norm(counter):
    """Content lines, blank and pure-brace lines dropped: they move with reformatting."""
    return collections.Counter({k: v for k, v in counter.items()
                                if k.strip() not in ("", "{", "}", "};")})


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("tree")
    ap.add_argument("old", help="old-base:old-head")
    ap.add_argument("new", help="new-base:new-head")
    ap.add_argument("--expect-only-old", action="append", default=[])
    ap.add_argument("--expect-only-new", action="append", default=[])
    ap.add_argument("--show", type=int, default=12, help="lines of difference to print per file")
    args = ap.parse_args(argv[1:])

    ob, oh = args.old.split(":")
    nb, nh = args.new.split(":")
    old = delta(args.tree, ob, oh)
    new = delta(args.tree, nb, nh)

    print("old  %s..%s   %d files" % (ob, oh, len(old)))
    print("new  %s..%s   %d files" % (nb, nh, len(new)))

    bad = 0
    for f in sorted(set(old) | set(new)):
        skip_old = any(re.search(p, f) for p in args.expect_only_new)
        skip_new = any(re.search(p, f) for p in args.expect_only_old)
        if f not in new:
            print("  %-12s %s" % ("only-old" if not skip_old else "expected", f))
            continue
        if f not in old:
            print("  %-12s %s" % ("only-new" if not skip_new else "expected", f))
            continue
        oa, ora = norm(old[f][0]), norm(old[f][1])
        na, nra = norm(new[f][0]), norm(new[f][1])
        if (oa, ora) == (na, nra):
            print("  %-12s %s" % ("same", f))
            continue
        miss_a = oa - na      # content the old line added and the new one does not
        extra_a = na - oa     # content only the new line adds
        miss_r = ora - nra
        extra_r = nra - ora
        if not (miss_a or extra_a or miss_r or extra_r):
            print("  %-12s %s  (same lines, different grouping)" % ("moved", f))
            continue
        bad += 1
        print("  %-12s %s  added -%d/+%d  removed -%d/+%d"
              % ("DIFFERS", f, sum(miss_a.values()), sum(extra_a.values()),
                 sum(miss_r.values()), sum(extra_r.values())))
        for label, c in (("missing added", miss_a), ("extra added", extra_a),
                         ("missing removed", miss_r), ("extra removed", extra_r)):
            for line, n in list(c.items())[:args.show]:
                print("      %-16s %s%s" % (label, "%dx " % n if n > 1 else "", line[:140]))
    print("\n%d file(s) differ beyond the expected set" % bad)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
