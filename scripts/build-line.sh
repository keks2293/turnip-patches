#!/bin/bash
# Build one of the three paths, from one list, into its own tree and out directory.
#
#   scripts/build-line.sh <ours|armada|android> <level> [--apply-only] [--fresh]
#
# The paths differ only in the extra patches, so this script is thin: it composes the list with
# scripts/stack-compose.sh, lays it onto a tree, builds, and records what the .so came from.  It
# never touches the bench tree (mesa27-amble0065): a line built for release and a tree a candidate
# experiment is running must not share a checkout, which is how a rebuilt artefact once stopped
# matching its patch files.
#
#   ours     patches/RELEASE-STACK.txt                      glibc/MSM   out/p<level>
#   armada   that plus patches/stacks/extras/armada.txt     glibc/MSM   out/p<level>-armada
#   android  that plus patches/stacks/extras/android.txt    Bionic/KGSL out/android-p<level>
#
# The glibc paths are built with scripts/build-candidate.sh, one commit per patch file
# (scripts/apply-patch-stack.sh), so `git log` on the line reads as the patch list.  The Android
# path hands the composed list to scripts/build-turnip-android.sh, which owns the cross toolchain
# and the artefact class; it commits the stack as one commit, as it always has.
#
# --apply-only needs no artefact and no branch: it lays the list into the shared scratch tree
# ($TREES/apply-check, created on demand, reset before every run) and stops.  That is the check to
# run after any change to the patch files, and it is what a three-path comparison costs least: one
# Mesa checkout, not three.  Measured here: a Mesa worktree of this repository is 300 MB, the
# turnip-only meson build dir 90 MB on tmpfs, the artefact 11 MB.  The script still refuses a
# real build under MIN_FREE, because /var had 4.7 G free when those numbers were taken.
#
# Env:
#   BASE      Mesa commit the stack goes onto       (default adb5358d556)
#   MESA      git repository to take worktrees from (default .../mesa27-amble0065)
#   TREES     where worktrees live                  (default /var/home/armada/opencode/trees)
#   OUT       artefact root                         (default /var/home/armada/opencode/out)
#   MIN_FREE  required free GiB for a build         (default 2)
#   LEVEL is positional; the line is release-27.0.0-p<level> for `ours` and
#   release-27.0.0-p<level>-<variant> for the two variants.
#
# --fresh removes an existing worktree and branch first.
#
# Nothing here gates a build: the gates are docs/release.md's list, and the commands to run are
# printed at the end.
set -euo pipefail

die() { echo "build-line: $*" >&2; exit 1; }

[[ $# -ge 2 ]] || die "usage: build-line.sh <ours|armada|android> <level> [--apply-only] [--fresh]"
variant="$1"; level="$2"; shift 2
apply_only=""; fresh=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --apply-only) apply_only=1 ;;
        --fresh) fresh=1 ;;
        *) die "unknown option $1" ;;
    esac
    shift
done
[[ "$variant" == ours || "$variant" == armada || "$variant" == android ]] ||
    die "unknown path '$variant'. Extras live in patches/stacks/extras/, one file per path."

repo="$(cd "$(dirname "$0")/.." && pwd)"
BASE=${BASE:-adb5358d556}
MESA=${MESA:-/var/home/armada/opencode/mesa27-amble0065}
TREES=${TREES:-/var/home/armada/opencode/trees}
OUT=${OUT:-/var/home/armada/opencode/out}
MIN_FREE=${MIN_FREE:-2}

if [[ "$variant" == ours ]]; then
    line="release-27.0.0-p${level}"
    outdir="$OUT/p${level}"
elif [[ "$variant" == armada ]]; then
    line="release-27.0.0-p${level}-armada"
    outdir="$OUT/p${level}-armada"
else
    line="release-27.0.0-p${level}-android"
    # build-turnip-android.sh names the artefact directory android-<slug>, so the slug is the
    # level and the directory is out/android-p<level>, as the earlier rounds were named.
    line_slug="p${level}"
    outdir="$OUT/android-p${level}"
fi
stackfile="$TREES/stacks/${line}.txt"

mkdir -p "$TREES/stacks"
"$repo/scripts/stack-compose.sh" "$variant" -o "$stackfile"
entries="$(grep -c '\.patch$' "$stackfile")"
echo "path $variant: $entries patches onto $BASE -> $line"

stems=()
while read -r name; do
    [[ "$name" =~ ^#.*$ || -z "$name" ]] && continue
    stems+=("${name%.patch}")
done < "$stackfile"
[[ ${#stems[@]} -eq "$entries" ]] || die "composed list has $entries entries and ${#stems[@]} stems"

# ---------------------------------------------------------------- apply-only
if [[ -n "$apply_only" ]]; then
    wt="$TREES/apply-check"
    [[ -e "$wt" ]] || git -C "$MESA" worktree add --detach -f "$wt" "$BASE" >/dev/null 2>&1
    cd "$wt"
    git checkout -f "$BASE" -q
    git clean -qdf
    [[ -z "$(git status --porcelain)" ]] || die "$wt not clean after checkout $BASE"
    # Check, then apply for real: a patch's hunks fit only onto the tree its predecessors left
    # (0005 needs 0004's file), so a check-only loop would report the second patch as broken.
    n=0
    for stem in "${stems[@]}"; do
        n=$((n + 1))
        if [[ -f "$repo/patches/${stem}.patch" ]]; then
            patch="$repo/patches/${stem}.patch"
        else
            matches=("$repo/patches/${stem}"-*.patch)
            [[ -e "${matches[0]}" ]] || die "no patch matching $stem"
            patch="${matches[0]}"
        fi
        git apply --check "$patch" 2>/tmp/opencode/apply-check.log ||
            die "patch $n of $entries ($stem) does not apply: $(grep -m2 -E 'error|Hunk' /tmp/opencode/apply-check.log | tr '\n' ' ')"
        git apply "$patch"
    done
    echo "apply-only: $entries patches land on $line (tree $(git rev-parse --short HEAD), $(git diff --shortstat) )"
    git checkout -f "$BASE" -q && git clean -qdf
    exit 0
fi

# ---------------------------------------------------------------- real build
free=$(( $(df -BG --output=avail "$TREES" | tail -1 | tr -dc '0-9') ))
(( free >= MIN_FREE )) || die "$TREES has ${free}G free, a build needs ${MIN_FREE}G (worktree 300 MB, meson build dir 90 MB on tmpfs, artefact 11 MB, ccache growth). Free space under $TREES or out/, or set MIN_FREE."

if [[ "$variant" == android ]]; then
    # The cross recipe owns its tree: it checks out BASE, applies the list as one commit and bakes
    # MESA_GIT_SHA1_OVERRIDE from it.  Give it a dedicated directory so the shared bisect tree,
    # which other rounds use, is left alone.
    wt="$TREES/android-$line"
    if [[ -e "$wt" && -n "$fresh" ]]; then
        git -C "$MESA" worktree remove --force "$wt" || rm -rf "$wt"
    fi
    [[ -e "$wt" ]] || git -C "$MESA" worktree add --detach -f "$wt" "$BASE" >/dev/null 2>&1
    TREE="$wt" OUTROOT="$OUT" BASE="$BASE" \
        "$repo/scripts/build-turnip-android.sh" "$stackfile" "$line_slug"
    # The cross recipe commits the stack in $wt, so the identity of the tree is readable here.
    tree_sha="$(git -C "$wt" rev-parse HEAD)"
    diff_sha="$(git -C "$wt" diff "$BASE" HEAD | sha256sum | cut -d' ' -f1)"
    {
        echo "path:      android"
        echo "line:      $line  $tree_sha  (branch android-$line_slug)"
        echo "base:      $(git -C "$MESA" rev-parse --short "$BASE")"
        echo "stack:     $stackfile ($entries entries)"
        echo "stack-sha256:    $(sha256sum "$stackfile" | cut -d' ' -f1)"
        echo "tree-diff-sha256: $diff_sha"
        echo "so-sha256: $(sha256sum "$outdir/libvulkan_freedreno.so" | cut -d' ' -f1)"
        echo "built:     $(date -Is)"
        echo "toolchain: container aarch64 clang, not the NDK's; api and sdk in the build log"
    } > "$outdir/BUILD.txt"
    cat "$outdir/BUILD.txt"
    echo
    echo "next: the four readelf/nm checks of docs/build.md ran inside the build; a load test on a"
    echo "      device is what says the library is usable, and none has been run."
    exit 0
fi

wt="$TREES/$line"
if [[ -e "$wt" ]]; then
    if [[ -n "$fresh" ]]; then
        git -C "$MESA" worktree remove --force "$wt" || rm -rf "$wt"
        git -C "$MESA" branch -D "$line" 2>/dev/null || true
    else
        echo "reusing $wt (pass --fresh to rebuild it from $BASE)"
    fi
fi
if [[ ! -e "$wt" ]]; then
    git -C "$MESA" worktree add -f -b "$line" "$wt" "$BASE" >/dev/null
fi

cd "$wt"
[[ -z "$(git status --porcelain)" ]] || die "$wt is dirty; refuse to apply into a tree with changes"
head_now="$(git rev-parse HEAD)"
[[ "$head_now" == "$(git -C "$MESA" rev-parse "$BASE")" ]] ||
    die "$wt is at $head_now, not at $BASE; pass --fresh"

"$repo/scripts/apply-patch-stack.sh" "$wt" "$repo/patches" "${stems[@]}"
tree_sha="$(git rev-parse HEAD)"
diff_sha="$(git diff "$BASE" HEAD | sha256sum | cut -d' ' -f1)"
echo "line $line at $tree_sha"

mkdir -p "$(dirname "$outdir")"
rm -rf "$outdir"
# build-candidate.sh reads the commit from the tree, bakes it as MESA_GIT_SHA1_OVERRIDE and reads
# git-<sha10> back out of the .so, so the identity of the line is checked by that script.
SRC="$wt" OUT="$outdir" "$repo/scripts/build-candidate.sh"

{
    echo "path:      $variant"
    echo "line:      $line  $tree_sha"
    echo "base:      $(git -C "$MESA" rev-parse --short "$BASE")"
    echo "stack:     $stackfile ($entries entries)"
    echo "stack-sha256:    $(sha256sum "$stackfile" | cut -d' ' -f1)"
    echo "tree-diff-sha256: $diff_sha"
    echo "so-sha256: $(sha256sum "$outdir/libvulkan_freedreno.so" | cut -d' ' -f1)"
    echo "built:     $(date -Is)"
} > "$outdir/BUILD.txt"
cat "$outdir/BUILD.txt"

echo
echo "next (docs/release.md): the gate for what changed on this path, then"
echo "  scripts/make-release.sh $outdir $wt $BASE <level> --line $line"
