#!/bin/bash
# Lay the numbered patch files onto a branch as one commit per patch.
#
#   scripts/apply-patch-stack.sh <mesa-tree> <patch-dir> <number> [<number> ...]
#   scripts/apply-patch-stack.sh --list <patch-dir>
#
# Why a script: the ship line is defined by these patch files, and a release must be
# reproducible from them (docs/release.md, step 7). Hand-applying ten patches is where a
# stray context line gets baked into a tree that no one can rebuild - that is exactly how
# the p14 bundle drifted once (docs/release.md "Provenance").
#
# Each patch file's own header becomes the commit message: everything before the first
# `---` or `diff --git` line, so the `Relations:` line and the measured numbers in a patch
# header stay in the history instead of only in the file.
#
# The order on the command line is the order applied, which matters: 0010 requires 0005,
# 0014 needs 0013 for its content check (its header, and patches/INDEX.md).
# Fails on the first patch that does not apply cleanly, leaving the tree at the last good
# commit, because a fuzzily applied patch is a tree nobody else can reproduce: re-run that
# one patch by hand with -3way only after reading why it conflicts.
set -euo pipefail

die() { echo "apply-patch-stack: $*" >&2; exit 1; }

[[ $# -ge 1 ]] || die "usage: apply-patch-stack.sh <mesa-tree|--list> <patch-dir> [numbers...]"

if [[ "$1" == "--list" ]]; then
    dir="$2"
    for f in "$dir"/[0-9][0-9][0-9][0-9]-*.patch; do
        printf '%s\t%s\n' "${f##*/}" "$(head -1 "$f")"
    done
    exit 0
fi

tree="$1"
dir="$2"
shift 2
[[ -d "$tree/.git" || -f "$tree/.git" ]] || die "$tree is not a git tree"
[[ -d "$dir" ]] || die "$dir is not a directory"

cd "$tree"
if [[ -n "$(git status --porcelain)" ]]; then
    die "$tree has uncommitted changes; the stack must be applied to a clean tree"
fi

for number in "$@"; do
    if [[ -f "$dir/${number}.patch" ]]; then
        # Exact name, with or without a directory: a variant path names files outside patches/
        # (android/0902-...), whose stem does not end in a number followed by a dash.
        patch="$dir/${number}.patch"
    else
        matches=("$dir"/${number}-*.patch)
        [[ -e "${matches[0]}" ]] || die "no patch matching $number in $dir"
        [[ ${#matches[@]} -eq 1 ]] || die "$number matches ${#matches[@]} files: ${matches[*]##*/}"
        patch="${matches[0]}"
    fi

    # --check first: git apply is all-or-nothing per invocation, but the message says which
    # hunk failed, which is the information needed to resolve it against a moved upstream.
    if ! git apply --check --verbose "$patch" 2>/tmp/opencode/apply-check.log; then
        echo "PATCH $number does not apply to $(git rev-parse --short HEAD):" >&2
        grep -E 'error|Hunk' /tmp/opencode/apply-check.log | head -12 >&2
        die "resolve by hand, then commit; do not use --3way blind (README: no fuzz)"
    fi

    git apply "$patch"
    # `-a` alone does not stage a file the patch creates, and a commit missing a new file is
    # exactly the silent drift this script exists to prevent (no release-set patch adds a file
    # today, so nothing has caught it yet).
    git add -A
    # The commit message is the patch header. Drop the mail-style trailer block and the
    # diffstat that format-patch would have produced; keep prose and Relations.
    msg="$(awk '
        /^(diff --git|---($| )|\+\+\+ )/ { exit }
        /^(From|Subject:|Date:|Index:|===)/ { exit }
        { print }' "$patch" | sed -e :a -e '/^\n*$/{$d;N;ba' -e '}')"
    [[ -n "$msg" ]] || msg="apply ${patch##*/}"

    git commit -q -a -m "$msg"
    # Mesa's AGENTS.md requires a label on AI-authored or AI-assisted commits. The patch
    # headers carry no trailers, so add the one that says the user drove the work; an
    # existing trailer (cherry-picked history) is left alone.
    if ! git log -1 --format=%B | grep -qE '^(Generated-by|Assisted-by):'; then
        git commit -q --amend -m "$(git log -1 --format=%B)
Assisted-by: LLM"
    fi
    echo "$number  $(git rev-parse --short HEAD)  ${patch##*/}"
done

echo "tree: $(git rev-parse --short HEAD)  $(git status --porcelain | wc -l) dirty paths"
