#!/usr/bin/env python3
"""Write patches/INDEX.md: what every patch file is, in which set it lives, and what it
depends on.

    scripts/patch-index.py                      # write INDEX.md without the apply test
    scripts/patch-index.py --mesa <tree> --base <sha>   # also compute the apply order
    scripts/patch-index.py --check              # fail if INDEX.md is stale or a link is dead

Why a script and not a hand-written table: the hand-written one was the problem. The
README carried a per-patch table of prose rows, half of it a copy of the patch headers, and
it still did not answer "what needs what" - the answer lived in the `Relations:` line of
each of 49 files. This script reads those lines, computes the apply constraint from the
files themselves, and fails when a header names an evidence path that does not exist, which
is the failure mode that had already happened twice (a `patches/dropped/` directory and an
`experiments/` directory, both deleted, both still referenced as if they were there).

The apply test answers one question per patch: does it apply cleanly onto a clean tree at
--base, and if not, which is the earliest prefix of the release order it does apply onto.
That is a structural fact about the diff (context lines), not the semantic relation, so the
`Relations:` column stays in the table and the computed column is labelled for what it is.

The order used for the prefix test is patches/RELEASE-STACK.txt, which is the order the
bundle applies them in (docs/release.md).
"""
import argparse
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Reading aid for the table, in this order. A patch is placed by the function its hunks sit
# in (a `tu_cmd_buffer.cc` patch about `tu_init_hw()` is not about the same thing as one
# about `tu6_render_tile()`), and by the file it touches when no known function matches.
# The file list behind each row is the fact; these names are only how the rows are sorted.
AREAS = [
    # The four groups are also the four bisect stacks (patches/stacks/, --stacks), so a
    # patch must land in the group of the mechanism it changes: a group has to build and
    # run on its own, and the subsystem boundaries are what makes that answer mean
    # something. Two rules below were wrong in ways that split one mechanism in two:
    # the autotune default flips (0056/0058/0060, all of tu_autotune.cc) fell to the
    # device rule, and a bare "tu_device" matched the parameter type of any function
    # taking a tu_device pointer.
    (("tu_init_hw",), "Device init, state and the debug environment"),
    (("tu6_render_tile", "tu_set_render_mode", "tu_render_pass", "tu_cmd_render",
      "tu6_emit_flushes", "tu6_emit_sysmem", "get_optimal_mode", "tu_autotune"),
     "Render mode, render passes and waits"),
    (("tu_copy", "tu_clear", "tu_blit", "tu_cmd_resolve", "tu_exec"),
     "Copy, clear and resolve"),
    (("tu_execute_commands", "tu_BeginCommandBuffer", "tu_EndCommandBuffer", "dirty"),
     "Device init, state and the debug environment"),
    (("fd6_ubwc_compat_mode", "tu6_format", "tu_image", "tu6_layout", "fd6_layout",
      "vkGetPhysicalDeviceImageFormatProperties", "tu_CreateImage"),
     "Image layout, formats and UBWC compatibility"),
    (("tu_force_props", "tu_physical_device", "tu_device_properties", "tu_dri"),
     "Device init, state and the debug environment"),
]

GROUP_ORDER = [
    "Image layout, formats and UBWC compatibility",
    "Copy, clear and resolve",
    "Render mode, render passes and waits",
    "Device init, state and the debug environment",
    "Other",
]

EVIDENCE_RE = re.compile(
    r"(?<![A-Za-z0-9._/-])(?:results|tests|scripts|docs|patches|image-build|container)/"
    r"[A-Za-z0-9._*{}/-]+\.(?:patch|log|c|cc|py|sh|md|json|glsl|spv\.h)")

# A name with a glob or an ellipsis in it names a family of files, not one file, so it
# cannot be resolved: the examples in patch headers are written that way on purpose.
def is_pattern(path):
    return any(c in path for c in "*{?") or path.endswith("…")


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def header_of(text):
    """Everything before the diff: the prose a patch file carries."""
    lines = []
    for line in text.splitlines():
        if line.startswith("--- a/") or line.startswith("diff --git "):
            break
        lines.append(line)
    return "\n".join(lines)


def subject_of(header):
    for line in header.splitlines():
        if line.strip():
            return line.strip()
    return "(no subject)"


def relations_of(header):
    m = re.search(r"^Relations:\s*(.*?)(?:\n\s*\n|\Z)", header, re.S | re.M)
    if not m:
        return ""
    return " ".join(m.group(1).split())


def functions_of(text):
    """The enclosing function of each hunk, from the @@ header line."""
    out = []
    for m in re.finditer(r"^@@ [^@]+@@\s*(.*)$", text, re.M):
        name = m.group(1).strip()
        if name:
            out.append(name)
    return out


def files_of(text):
    return sorted({m.group(1) for m in re.finditer(r"^\+\+\+ b/(.+)$", text, re.M)
                   if m.group(1) != "/dev/null"})


FILE_GROUPS = [
    (("freedreno_ubwc.h", "fd6_format_table.c", "fd6_format_table.h", "fd6_layout.c",
      "tu_formats.cc", "tu_formats.h", "tu_image.cc", "tu_image.h", "tu_device_properties"),
     "Image layout, formats and UBWC compatibility"),
    (("tu_clear_blit.cc", "tu_copy_blit", "tu_cmd_resolve"), "Copy, clear and resolve"),
    (("tu_pass.cc", "tu_autotune", "tu_pass.h"), "Render mode, render passes and waits"),
    (("tu_cmd_buffer.cc", "tu_cmd_buffer.h", "tu_batch.cc", "tu_dri.c", "tu_device.cc",
      "tu_physical_device", "freedreno_devices.py"),
     "Device init, state and the debug environment"),
]


def group_of(files, funcs):
    """The group of a patch: the first area whose function name appears in a hunk header,
    else the first file rule that matches. Deterministic: both lists are ordered."""
    joined = " ".join(funcs)
    for keys, name in AREAS:
        if any(k in joined for k in keys):
            return name
    for files_keys, name in FILE_GROUPS:
        if any(os.path.basename(f) in files_keys for f in files):
            return name
    return "Other"


def evidence_of(header):
    return sorted(set(EVIDENCE_RE.findall(header)))


def stack_order():
    path = os.path.join(REPO, "patches", "RELEASE-STACK.txt")
    names = [ln.strip() for ln in read(path).splitlines()
             if ln.strip().endswith(".patch")]
    return names


# The bisect stack files (--stacks) are named after their group; the slug is the
# tag/asset fragment, so it stays short and free of punctuation.
GROUP_SLUG = {
    "Image layout, formats and UBWC compatibility": "g1-image-formats",
    "Copy, clear and resolve": "g2-copy-clear-resolve",
    "Render mode, render passes and waits": "g3-render-mode-waits",
    "Device init, state and the debug environment": "g4-device-init-state",
    "Other": "g5-other",
}


def slug_of(group):
    if group in GROUP_SLUG:
        return GROUP_SLUG[group]
    return re.sub(r"-+", "-", re.sub(r"[^a-z0-9]+", "-", group.lower())).strip("-")


def groups_of(names):
    """group -> members, in release order (the order of `names` is the release order)."""
    by_group = {}
    for name in names:
        text = read(os.path.join(REPO, "patches", name))
        by_group.setdefault(group_of(files_of(text), functions_of(text)), []).append(name)
    return by_group


def write_stacks(directory):
    """One stack file per release-set group, plus clean.txt: debugging artefacts for
    bisecting a behaviour change to a single group (docs/release.md, "Bisect releases").
    Same format as RELEASE-STACK.txt: a comment header, then the files in release order."""
    os.makedirs(directory, exist_ok=True)
    names = stack_order()
    base = base_from_stack() or "<base>"
    written = []

    def emit(fname, header, members):
        path = os.path.join(directory, fname)
        with open(path, "w") as f:
            f.write(header)
            for m in members:
                f.write(m + "\n")
        written.append((fname, len(members)))

    emit("clean.txt",
         f"# Bisect stack: clean - no patches at all: Mesa 27.0.0-devel {base} itself.\n"
         "# A debugging artefact for A/B against the group stacks and the full release\n"
         "# (docs/release.md, \"Bisect releases\"); not a recommended driver on its own.\n"
         "# Generated by scripts/patch-index.py --stacks; do not edit by hand.\n",
         [])
    by_group = groups_of(names)
    order = GROUP_ORDER + [g for g in by_group if g not in GROUP_ORDER]
    for group in order:
        members = by_group.get(group)
        if not members:
            continue
        emit(f"{slug_of(group)}.txt",
             f"# Bisect stack: {group} - the members of that group of the release set, in\n"
             f"# release order, onto Mesa 27.0.0-devel {base}. One group on a clean base: a\n"
             "# debugging artefact for bisecting a behaviour change to a single group\n"
             "# (docs/release.md, \"Bisect releases\"); not the recommended driver - that is\n"
             "# the full patches/RELEASE-STACK.txt. Generated by scripts/patch-index.py\n"
             "# --stacks; do not edit by hand.\n",
             members)
    for fname, n in written:
        print(f"wrote {os.path.join(directory, fname)} ({n} patches)")
    return written


def apply_facts(targets, prefixes, mesa, base):
    """key -> (applies_standalone, the last patch of `prefixes_for_key` that was needed).

    The name, not a count: `prefixes_for_key` is per target, because a file of one stack can
    need a prefix from another; the mechanism is per target, not global."""
    def git(*args, **kw):
        return subprocess.run(["git", *args], cwd=mesa, capture_output=True, text=True, **kw)

    def clean():
        git("checkout", "-f", base)
        git("clean", "-qdf")
        if git("status", "--porcelain").stdout.strip():
            sys.exit(f"{mesa} is not clean after checkout {base}; refusing to test there")

    facts = {}
    for key, patch, prefixes_for_key in targets:
        clean()
        if git("apply", "--check", patch).returncode == 0:
            facts[key] = (True, 0)
            continue
        result = (False, None)
        for j, prev in enumerate(prefixes_for_key, start=1):
            r = git("apply", prev)
            if r.returncode != 0:
                sys.exit(f"prefix broken: {prev} does not apply: {r.stderr[:200]}")
            if git("apply", "--check", patch).returncode == 0:
                result = (False, os.path.basename(prev))
                break
        facts[key] = result
        if result[1] is None:
            print(f"  !! {key} does not apply even after the whole release set", file=sys.stderr)
    clean()
    return facts


# The lint has two severities. The shipped line - the README, a patch header, and the four
# documents a release is read through - is held to the harder standard, because that is where a
# reader of a release goes to check a claim. An archived report or a dated audit section is
# advisory: it records what was named on the day, and a name that no longer resolves there is
# history, not a broken pointer.
SHIPPED = ("README.md", "patches/", "docs/release.md", "docs/measurements.md",
           "docs/README.md", "docs/build.md")
# Patch files deleted on purpose; the number is never reused and the gap is explained in
# patches/INDEX.md, so naming one of them is a historical reference (see "Numbering" there).
# 0901 and 0903 are the withdrawn Android gralloc import (docs/a740-safety-review-2026-12-07.md);
# the pattern accepts a variant directory so those two are recognised as withdrawn too.
DELETED_PATCHES = {"0035", "0043", "0049", "0901", "0903"}
# Retired to patches/dropped/ by the 2026-12-19 audit: kept as records, in no recipe.
# 0011 and 0012 were retired with the audit and restored the same day by the
# provisional-drop review (measured clear-traffic win, no conformance delta);
# they are back in patches/ and out of this set.
DROPPED_PATCHES = {"0008", "0013", "0015", "0016", "0017", "0023",
                   "0034", "0038", "0040", "0042", "0045", "0046", "0052", "0061",
                   "0065", "0070", "0072", "0075", "0077"}
# Moved to patches/waiting-for-mr/ on 2026-12-19 while an upstream MR carries the same
# change: 0051 is the local port of mesa!47479 (Danil) and left the release set the
# same day; the number stays reserved until that MR merges.
WAITING_PATCHES = {"0051"}
DELETED_RE = re.compile(r"patches/(?:[a-z]+/)?(\d{4})-")
# Paths quoted out of other projects' repositories (patches/PATCHES.md cites ROCKNIX and
# batocera trees, the armada trio quotes ROCKNIX's package layout).
EXTERNAL_TREE_DIRS = {"SM8550", "SM8750", "mesa3d"}


def severity(rel, why):
    if why != "missing":
        return "advisory"
    return "strict" if rel.startswith(SHIPPED) else "advisory"


def dead_links():
    """Paths named in a patch header, a doc or the README that are not in the tree.

    Evidence paths are how a claim is checked, so a path that does not resolve is a claim
    nobody can check.  out/ and /var/ paths are excluded: they are build products, not
    tracked files.
    """
    bad = []
    targets = ["README.md"]
    for root, dirs, files in os.walk(os.path.join(REPO, "patches")):
        dirs[:] = [d for d in dirs if not d.startswith(".")]
        for f in files:
            rel = os.path.relpath(os.path.join(root, f), REPO)
            # Retired patch headers are archived verbatim with their old paths.
            if rel.startswith("patches/dropped/") and f.endswith(".patch"):
                continue
            if f.endswith(".md") or f.endswith(".patch"):
                targets.append(rel)
    for root, dirs, files in os.walk(os.path.join(REPO, "docs")):
        dirs[:] = [d for d in dirs if not d.startswith(".")]
        for f in files:
            if f.endswith(".md"):
                targets.append(os.path.relpath(os.path.join(root, f), REPO))
    for rel in targets:
        text = read(os.path.join(REPO, rel))
        for path in sorted(set(EVIDENCE_RE.findall(text))):
            if is_pattern(path) or path.startswith("results/raw/"):
                continue      # a family of files, or a gitignored full run log
            if os.path.exists(os.path.join(REPO, path)):
                continue
            m = DELETED_RE.match(path)
            if m and (m.group(1) in DELETED_PATCHES or m.group(1) in DROPPED_PATCHES
                      or m.group(1) in WAITING_PATCHES):
                bad.append((rel, path, "names a deleted, dropped or MR-waiting patch file, "
                                       "a documented gap"))
            elif os.path.basename(os.path.dirname(path)) in EXTERNAL_TREE_DIRS:
                bad.append((rel, path, "a path in another project's tree"))
            elif not subprocess.run(["git", "ls-files", "--error-unmatch", path],
                                    cwd=REPO, capture_output=True).returncode == 0:
                bad.append((rel, path, "untracked" if path.endswith(".log") else "missing"))
    return [(rel, path, why, severity(rel, why)) for rel, path, why in bad]


RELEASE_COLS = ["patch", "what it does", "applies onto the base",
                "numbers its own header names", "evidence"]
CANDIDATE_COLS = ["patch", "what it does", "applies onto the base",
                  "line it was written against", "evidence"]


def table(rows, header, cols):
    out = [f"### {header}", "", "| " + " | ".join(cols) + " |",
           "|" + "|".join("---" for _ in cols) + "|"]
    for r in rows:
        out.append("| " + " | ".join(r) + " |")
    out.append("")
    return out


def cell(text, limit=150):
    text = text.replace("|", "/").strip()
    if len(text) > limit:
        text = text[:limit - 1].rsplit(" ", 1)[0] + "…"
    return text or "—"


def base_from_stack():
    """The base commit, from the header comment of patches/RELEASE-STACK.txt."""
    text = read(os.path.join(REPO, "patches", "RELEASE-STACK.txt"))
    for line in text.splitlines():
        if not line.startswith("#"):
            break
        m = re.search(r"\b([0-9a-f]{9,40})\b", line)
        if m and not re.search(r"release-|branch", line[:m.start()]):
            return m.group(1)
    return None


def build(facts, lint, tested):
    names = stack_order()
    top = sorted(f for f in os.listdir(os.path.join(REPO, "patches"))
                 if f.endswith(".patch"))
    if set(top) != set(names) or len(top) != len(names):
        sys.exit("patches/*.patch and RELEASE-STACK.txt disagree; "
                 "fix one of them before generating the index")
    cand = sorted(f for f in os.listdir(os.path.join(REPO, "patches", "candidate"))
                  if f.endswith(".patch"))
    diag = sorted(f for f in os.listdir(os.path.join(REPO, "patches", "diag"))
                  if f.endswith(".patch"))
    image = sorted(f for f in os.listdir(os.path.join(REPO, "patches", "armada"))
                   if f.endswith(".patch"))
    android = sorted(f for f in os.listdir(os.path.join(REPO, "patches", "android"))
                     if f.endswith(".patch"))
    dropped = sorted(f for f in os.listdir(os.path.join(REPO, "patches", "dropped"))
                     if f.endswith(".patch"))
    waiting = sorted(f for f in os.listdir(os.path.join(REPO, "patches", "waiting-for-mr"))
                     if f.endswith(".patch"))
    # Imports are counted here so that a reader can see the difference between the two kinds of
    # file name under patches/: ours, and somebody else's kept for re-diffing.
    external = sorted(os.path.relpath(os.path.join(root, f), os.path.join(REPO, "patches"))
                      for root, dirs, files in
                      os.walk(os.path.join(REPO, "patches", "external"))
                      for f in files if f.endswith(".patch"))

    lines = []
    lines.append("# Patch index")
    lines.append("")
    base = base_from_stack()
    lines.append("Generated by `scripts/patch-index.py`"
                 + (f", base Mesa `{base[:11]}`, apply test run" if tested
                    else ", apply test not run (re-run with --mesa and --base)")
                 + ". Do not edit it by hand. It lists every"
                 "\n`.patch` file a recipe here applies, which set it belongs to, and what the file"
                 "\nitself says about its dependencies. The reasoning and the measured numbers are"
                 "\nin each patch header, and the record of a measurement is the log in the last"
                 "\ncolumn: this table is a map, not a summary.")
    lines.append("")
    lines.append(f"- `patches/*.patch` ({len(names)}) - the release set, applied in the order of"
                 "\n  `patches/RELEASE-STACK.txt`. It is exactly the set a source bundle carries."
                 f"\n- `patches/candidate/` ({len(cand)}) - measured, not shipped, in no release."
                 f"\n- `patches/dropped/` ({len(dropped)}) - retired from the release and candidate"
                 "\n  sets by the 2026-12-19 audit; kept as records, applied by no recipe:"
                 "\n  `patches/dropped/README.md`."
                 f"\n- `patches/waiting-for-mr/` ({len(waiting)}) - waiting on an upstream MR that"
                 "\n  carries the same change; kept as records, applied by no recipe:"
                 "\n  `patches/waiting-for-mr/README.md`."
                 f"\n- `patches/diag/` ({len(diag)}) - instrumented builds that prove a hypothesis or"
                 "\n  price a mechanism. Index and verdicts: `patches/diag/README.md`."
                 f"\n- `patches/armada/` ({len(image)}) - device-image patches, substituted into the"
                 "\n  mesa spec by `image-build/build.sh`, and the extras of the `armada` build path."
                 "\n  Not driver work, never in a bundle: `patches/PATCHES.md`."
                 f"\n- `patches/android/` ({len(android)}) - `0904`, the NIR 32-bit offset wrap (the same"
                 "\n  hunk as the Linux-side `rm/nir-offset-wrap`), carried by the Banners AIO stack."
                 "\n  The NDK r29 cross-build fix `0902` came off on 2026-12-27 - a no-op for the"
                 "\n  distro-clang toolchain this repo builds with, record:"
                 "\n  `patches/dropped/README.md`. Details: `docs/build.md`.")
    lines.append(f"- `patches/external/` ({len(external)} `.patch` files, plus the python editors"
                 "\n  that shipped with them) - verbatim copies of another project's patches, kept so"
                 "\n  an import can be re-diffed against its source. No recipe here applies them:"
                 "\n  `patches/external/adreno-tools-v40/FILES-SHA256.txt` is their identity, and what"
                 "\n  we took from that set (`patches/android/0901`, and its follow-up 0903) was dropped"
                 "\n  on 2026-12-07: no difference was seen on the device with them. Both files stay in"
                 "\n  the git history, as do the branches and the tag built with them.")
    lines.append("")
    lines.append("Three build paths, one list: `scripts/build-line.sh <ours|armada|android>` builds"
                 "\n`patches/RELEASE-STACK.txt` - the release set, which is the whole of the `ours` path"
                 "\n- then the extras of `patches/stacks/extras/<path>.txt`. `stack-compose.sh` prints"
                 "\nthe list; `build-line.sh --apply-only` lands it in a scratch tree and stops.")
    lines.append("")
    if tested:
        lines.append("`applies onto the base` is computed by `git apply --check` in a clean tree:"
                     "\n`yes` means nothing else is needed, `after `00NN` names the last patch of the"
                     "\nrelease prefix whose context the hunks fit into. That is a fact about hunks."
                     "\nIt is not the relation a patch needs at run time, which no apply test can see;"
                     "\nthat relation is stated in each header's `Relations:` line, and the"
                     "\n`numbers its own header names` column points at it.")
        lines.append("")
    strict = [b for b in lint if b[3] == "strict"]
    if strict:
        lines.append(f"**{len(strict)} evidence paths in the shipped line do not resolve** - a claim"
                     " in those headers cannot be checked until they do. `scripts/patch-index.py`"
                     " prints them.")
        lines.append("")
    if len(lint) > len(strict):
        lines.append(f"{len(lint) - len(strict)} further names do not resolve and are reported as"
                     " advisory: they are in an archived report or a dated audit section, they name"
                     " a patch file that was deleted on purpose (see Numbering above), or they are"
                     " paths in another project's tree.")
        lines.append("")

    def rows_for(file_list, where, fourth):  # fourth(named, written, relations)
        rows = []
        for name in file_list:
            text = read(os.path.join(REPO, "patches", where, name) if where
                        else os.path.join(REPO, "patches", name))
            head = header_of(text)
            funcs = functions_of(text)
            files = files_of(text)
            number = name[:4]
            if facts:
                standalone, prev = facts.get(name, (None, None))
                if standalone:
                    applies = "yes"
                elif prev:
                    applies = f"after `{prev[:4]}`"
                else:
                    applies = "not on this base"
            else:
                applies = "n/a"
            ev = evidence_of(head)
            # a log is the record of a measurement, a probe or script is how it is repeated:
            # both are worth the column, a pointer back to a document is not.
            rank = {"log": 0, "c": 1, "py": 1, "sh": 1, "cc": 1, "glsl": 2}
            ev.sort(key=lambda p: (rank.get(p.rsplit(".", 1)[-1], 9), p))
            named = sorted({n for n in re.findall(r"\b00\d\d\b", relations_of(head))}
                           - {number})
            src = re.search(r"Source base:\s*([0-9a-f]{7,40})", head)
            written = f"`{src.group(1)[:11]}`" if src else "the current line"
            rows.append((f"**{name[:-6]}**", cell(subject_of(head)), applies,
                         fourth(named, written, cell(relations_of(head), 160)),
                         " ".join(f"`{p}`" for p in ev[:4]) or "—"))
        return rows

    by_group = groups_of(names)
    order = GROUP_ORDER + [g for g in by_group if g not in GROUP_ORDER]
    for group in order:
        members = by_group.get(group)
        if not members:
            continue
        members.sort()
        lines += table(rows_for(members, None, lambda named, written, rel:
                                ", ".join(f"`{n}`" for n in named) or "—"),
                       f"Release set - {group}", RELEASE_COLS)

    lines += table(rows_for(cand, "candidate",
                            lambda named, written, rel: written + (
                                f"; {rel}" if rel else "")),
                   "Candidates (in no release)", CANDIDATE_COLS)
    lines.append("A candidate that names another line is a file kept as it was measured: that"
                 " commit is the tree it was written against, so the `applies onto the base` column"
                 " is the answer to \"what has to happen before this can be measured again\" - most"
                 " of them need nothing beyond a prefix of the release set, and the one marked"
                 " `not on this base` needs its hunks redone.")
    lines.append("")
    lines += table(rows_for(waiting, "waiting-for-mr",
                            lambda named, written, rel: rel or "—"),
                   "Waiting for an upstream MR (in no release)",
                   ["patch", "what it does", "relations and the MR it waits for", "evidence"])
    lines.append("A waiting file is a change an upstream MR carries too; the stack waits for that"
                 " MR instead of shipping a local copy. When the MR merges, the upstream version"
                 " replaces the file and the number is retired for good.")
    lines.append("")
    lines += table(rows_for(android, "android",
                            lambda named, written, rel: written + (
                                f"; {rel}" if rel else "")),
                   "Android artefact (never in a Linux release)", CANDIDATE_COLS)
    lines.append("One file is all the Android path adds beyond the release set, so it is"
                 " tabulated here rather than in a document of its own: the recipe, and the checks"
                 " that decide whether a library is an Android driver, are in `docs/build.md`.")
    lines.append("")
    lines.append("Diagnostic and image patches are indexed where they are explained:"
                 " `patches/diag/README.md` (what each probe isolates and what it answered)"
                 " and `patches/PATCHES.md` (where the four image patches come from).")
    used = sorted(int(n[:4]) for n in names + cand + dropped + waiting if n[:4].isdigit())
    nxt = used[-1] + 1 if used else 1
    lines += ["", "## Numbering", "",
              "The `00NN` numbers are this repository's queue, not upstream's: a commit in the mesa",
              "fork carries no number. A number is never reused, so the sequence has gaps and each",
              "gap is a decision:",
              "",
              "- `0001`-`0003` are the device-image patches, in `patches/armada/`.",
              "- `0035` and `0049` were deleted on 2026-12-01: each of them alone is a worse state",
              "  than 0051, which is their combination. Their measurements stay in the backlog and",
              "  in `results/`, together with the sha256 of the deleted files.",
              "- `0043` was renamed `0062` when it joined the release set, which is why a number",
              "  from further along the line had to be taken for it.",
              "- `0063` was withdrawn before it was released.",
              "- `0084` was built and never measured.  It skipped a render pass' autotune entry",
              "  when no metric was on for that pass, keeping the key, the history lookup and the",
              "  note that some instance reads the destination.  That left the mode answer still",
              "  coming out of the history, so no pair of arms could separate a saving from a",
              "  different mode; `0086` answers such a pass from the model itself and can be gated",
              "  against itself through `TU_DEBUG=no_unsampled_fast`.  Neither 0084 file is in",
              "  `patches/`; branch `cand-0084` holds the source.",
              "- `0085` is a null, not a shipped change: repacking the render-pass history so the",
              "  fields the decision reads share a cache line made the lookup no faster, and the",
              "  drift it did show is positive in kinds the patch cannot reach (`set_viewport`,",
              "  `barrier_*`, `dispatch`).  Its record is `results/autotune-history-layout-0085.log`,",
              "  which refutes the data-layout reading of the ~500 ns history step and names `0086`.",
              "- `0901` and `0903` were the imported Adreno-Tools gralloc/AHB work and its import",
              "  checks. They were built into `27.0.0-devel-android-p67` and withdrawn from the",
              "  recipes on 2026-12-07: no measured difference (docs/a740-safety-review-2026-12-07.md).",
              "  `patches/android/0902`, the NDK r29 cross-build fix that stayed with them, came off",
              "  every stack on 2026-12-27: a no-op for the distro-clang toolchain",
              "  (patches/dropped/README.md).",
              "- The 2026-12-19 audit retired 16 files to `patches/dropped/`: 0011, 0012, 0015, 0016,",
              "  0017, 0023 and 0061 from the release set, and 0034, 0038, 0040, 0042, 0045, 0046,",
              "  0052, 0065 and 0070 from the candidates. A second pass the same day dropped 0008,",
              "  0013, 0075 and 0077 from the release set: 0008's device quirk was unproven on gen2",
              "  and its gate only hardened a shape outside the Specification, 0013 hardened a missing",
              "  barrier, and 0075/0077 guarded invalid NULL-memory binds. All are records, in no",
              "  recipe; the reason for each is in `patches/dropped/README.md`.",
               "- The 2026-12-19 provisional-drop review restored `0011` and `0012` to the release",
               "  set (the line is 44 commits, `tmp-audit-restore`): measured -64.4% and -33.6% per",
               "  clear on the kept UBWC lists, a 90/90 EXACT matrix, and the new",
               "  `tests/a740-ubwc-list-clearval-probe.c` closes the fast-clear-metadata risk. The",
               "  same review re-measured 0023 (-0.9%, inside a 313 ns floor) and 0052 (packet-",
               "  identical streams on the current line); both drops stand.",
              "- `0051` moved to `patches/waiting-for-mr/` on 2026-12-19: mesa!47479 (Danil)",
              "  carries the same sparse answer upstream, and the stack waits for that MR instead",
              "  of shipping a local port; the number stays reserved until it merges. The",
              "  sparseResidencyImage2D gate half of `0004` left the release set the same day and",
              "  has no file of its own; `0004` stays in the release as the pure predicate move,",
              "  and `patches/waiting-for-mr/README.md` records both.",
              "- The 2026-12-30 review narrowed `0012` and slimmed mesa!47708 to two commits.",
              "  `0006` left the MR - no client builds a list that needs `B8G8R8A8_INT`, and its",
              "  row was the one the review objected to. The same review wrote",
              "  `tests/a740-ubwc-list-roundtrip-probe.c`, which writes and reads one image",
              "  through pairs of typed views of a single mutable list (writer and reader in",
              "  separate submissions), and it found that `R16G16B16A16_FLOAT` does not belong in",
              "  the integer class: on a740 such a list kept UBWC and every half-float read of",
              "  integer-written data came back wrong from 64 texels wide - one 512 byte UBWC",
              "  tile - while the raw bits by copy, the integer view and `TU_DEBUG=noubwc` were",
              "  all correct. `0012` now ships without that row:",
              "  `results/mr47708-roundtrip-a740-836d943dbf-*.log` is the failure,",
              "  `results/mr47708-roundtrip-a740-fad0a3d87c-*.log` and",
              "  `results/mr47708-r16-float-a740-fad0a3d87c.log` the narrowed PASS. Any release",
              "  line built before this date carries the wide hunk and the same read corruption:",
              "  re-export it.",
              "- On 2027-01-01 `0006` left the release set too: no client builds a list that",
              "  needs `B8G8R8A8_INT`, and the row was never probed on a GPU. It moved to",
              "  `patches/dropped/` (`patches/dropped/README.md`); the release set is 44 files.",
              "  `0011` and `0012` edit other rows of the same file and apply on `7b0e7e5b942`",
              "  without it; `android-p87` was rebuilt without it.",
              f"- The next free number is `{nxt:04d}` (the highest in use, `{used[-1]:04d}`).",
              "",
              "`patches/diag/` numbers are a separate series and may repeat a release number -",
              "`0028-`, `0029-` and `0031-` each name two diagnostic files - because nothing orders",
              "them and no release contains them.",
              "",
              "`patches/android/` is a third series, numbered `09NN`: it belongs to the Android "
              "artefact of `scripts/build-line.sh android`, its order comes from "
              "`patches/stacks/extras/android.txt`, and no Linux release or source bundle contains "
              "it. The path adds nothing beyond the release set since 2026-12-27, when `0902` came "
              "off - a no-op for the distro-clang toolchain, record in `patches/dropped/README.md` "
              "- after `0901` (the imported gralloc and AHB work) and `0903` (its import checks) "
              "were dropped on 2026-12-07; all three stay in the git history, with the branches and "
              "the tags built from them.",
              "",
              "## Applying the set", "",
              "Sorted file name order is the release order, and the release order is what a bundle"
              " applies:",
              "",
              "```sh",
              "for p in patches/0*.patch; do git apply \"$p\"; done",
              "```",
              "",
              "`scripts/apply-patch-stack.sh <mesa-tree> patches --list` prints the same list, and"
              " with numbers given it lays them onto a tree as one commit per patch, using each"
              " file's own header as the commit message (that is how a ship line is rebuilt, see"
              " `docs/release.md`). A patch that does not apply cleanly stops the script: no"
              " `--3way`, no fuzz, because a fuzzily applied stack is a tree nobody else can"
              " reproduce."]
    lines.append("")
    return "\n".join(lines) + ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mesa", help="Mesa tree to run the apply test in")
    ap.add_argument("--base", help="base commit of the release line")
    ap.add_argument("--check", action="store_true",
                    help="fail if patches/INDEX.md differs from the generated text")
    ap.add_argument("--stacks", metavar="DIR",
                    help="write one stack file per release-set group, plus clean.txt, into DIR")
    args = ap.parse_args()

    if args.stacks:
        write_stacks(args.stacks)
        if not args.mesa and not args.check:
            # stacks only: INDEX.md is not rewritten, because without --mesa its
            # apply-fact column would lose the computed facts and go stale.
            return

    names = stack_order()
    pdir = os.path.join(REPO, "patches")
    stamp = os.path.join(pdir, "INDEX.md")
    facts = {}
    if args.mesa:
        if not args.base:
            sys.exit("--mesa needs --base")
        cand = [os.path.join("candidate", f) for f in
                sorted(os.listdir(os.path.join(pdir, "candidate")))
                if f.endswith(".patch")]
        targets = [(n, os.path.join(pdir, n),
                    [os.path.join(pdir, p) for p in names[:i]])
                   for i, n in enumerate(names)]
        targets += [(os.path.basename(c), os.path.join(pdir, c),
                     [os.path.join(pdir, p) for p in names]) for c in cand]
        andr = [os.path.join("android", f) for f in
                sorted(os.listdir(os.path.join(pdir, "android")))
                if f.endswith(".patch")]
        # The android files are tested as the build path lays them: in the order of
        # patches/stacks/extras/android.txt, with the release set behind them. Without these the
        # column would say "not on this base" about files that do.
        targets += [(os.path.basename(a), os.path.join(pdir, a),
                     [os.path.join(pdir, b) for b in andr[:i]] +
                     [os.path.join(pdir, p) for p in names])
                    for i, a in enumerate(andr)]
        print(f"apply test in {args.mesa} at {args.base} ({len(targets)} patch files)")
        facts = apply_facts(targets, names, args.mesa, args.base)

    lint = dead_links()
    strict = [b for b in lint if b[3] == "strict"]
    for rel, path, why, sev in lint:
        print(f"{'DEAD ' if sev == 'strict' else 'note '} {rel}: {path} ({why})",
              file=sys.stderr)

    text = build(facts, lint, bool(args.mesa))
    generated = text
    if args.check:
        if not os.path.exists(stamp):
            sys.exit("patches/INDEX.md does not exist; run without --check")
        current = read(stamp)
        if "apply test run" in current and not args.mesa:
            sys.exit("patches/INDEX.md carries computed apply facts; --check needs --mesa and --base")
        if current != generated:
            sys.exit("patches/INDEX.md is stale; re-run scripts/patch-index.py")
        if strict:
            sys.exit(f"{len(strict)} dead evidence path(s) in the shipped line")
        print("INDEX.md current, no dead paths")
        return
    with open(stamp, "w") as f:
        f.write(generated)
    print(f"wrote {stamp} ({len(names)} released, {len(strict)} dead paths in the shipped line,"
          f" {len(lint) - len(strict)} advisory)")


if __name__ == "__main__":
    main()
