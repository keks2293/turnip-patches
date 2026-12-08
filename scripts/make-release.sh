#!/bin/bash
# Assemble the two release assets: the driver zip and the source bundle.
#
#   scripts/make-release.sh <so> <mesa-tree> <base-sha> <level> [options]
#     --line <ref>     the ship line in <mesa-tree>; the re-applied tree must equal it
#     --work <dir>     staging directory (default /tmp/opencode/release-p<level>)
#     --vulkan <ver>   Vulkan version the built library reports (vulkaninfo --summary)
#     --stack <file>   the patch list to bundle (default patches/RELEASE-STACK.txt;
#                      the bisect stacks of patches/stacks/ are for debug releases)
#     --android        the other artefact class: meta.json says Bionic and KGSL
#
# --android exists because meta.json is read by driver managers, and the published
# 27.0.0-devel-android-p67 carries the Linux sentence in it ("Linux/glibc, MSM KMD ... NOT an
# Android/Bionic build") on a Bionic/KGSL library: the template had no second case.
#
# It does what docs/release.md asks and nothing else:
#
#  1. refuses a tree that still carries measurement code (the knob grep of the checklist);
#  2. installs the bundle before publishing it: the staged patches are applied into a
#     detached branch at <base-sha> with plain `git apply` - no --3way, no fuzz - and the
#     sha256 of `git diff <base-sha>` of that re-applied tree is the number written into
#     HOW-TO-APPLY.txt. The bench tree is never hashed: it is what the compiler saw, but
#     nobody else can reproduce it (checklist 7);
#  3. with --line, additionally checks the re-applied tree is identical to the line the
#     binary was built from, so the sentence "these patches rebuild this library" is
#     checked rather than asserted.
#
# The patches that go in are the ones listed in patches/RELEASE-STACK.txt, not a glob over
# patches/: that directory also holds candidates that are not in the shipped line, and two
# of them (0045, 0046) are alternatives to each other, so a glob is not an applyable set.
# Inside the bundle the set is contiguous enough that the plain sorted glob in
# HOW-TO-APPLY.txt reproduces it - step 2 applies it exactly that way, from the staged
# files, so the loop a stranger runs is the loop that was checked.
set -euo pipefail

die() { echo "make-release: $*" >&2; exit 1; }

[[ $# -ge 4 ]] || die "usage: make-release.sh <so> <mesa-tree> <base-sha> <level> [options]"
so="$1"; tree="$2"; base="$3"; level="$4"; shift 4

LINE="" WORK="" VULKAN="1.4" STACK="" CLASS="linux"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --line) LINE="$2"; shift 2 ;;
        --work) WORK="$2"; shift 2 ;;
        --vulkan) VULKAN="$2"; shift 2 ;;
        --stack) STACK="$2"; shift 2 ;;
        --android) CLASS="android"; shift ;;
        *) die "unknown option $1" ;;
    esac
done

repo="$(cd "$(dirname "$0")/.." && pwd)"
[[ -f "$so" ]] || die "no library at $so"
[[ -f "$tree/VERSION" ]] || die "$tree has no VERSION file"
ver="$(tr -d '[:space:]' < "$tree/VERSION")"
# The level is a number for a regular release (p65) and a label for a debug or bisect
# one (bisect-clean, bisect-g1-image-formats); the "p" prefix is only for the numbers.
if [[ "$level" =~ ^[0-9]+$ ]]; then pfx="p${level}"; else pfx="${level}"; fi
work="${WORK:-/tmp/opencode/release-${pfx}}"
zipname="Turnip_${ver}_${pfx}.zip"
bundle="turnip-${pfx}-source-bundle.tar.gz"

# 1. no measurement code in the source the library came from.
knobs=$(grep -rl 'TU_IMG_INV\|TU_B2I_SYNC\|TU_DBG_RM_HIST' "$tree/src/freedreno/" 2>/dev/null || true)
[[ -z "$knobs" ]] || die "measurement code in the tree, refusing to release: $knobs"

rm -rf "$work"; mkdir -p "$work/driver" "$work/bundle/patches"

# 2. stage the bundle: exactly the files the stack list names - by default the release
# set, with --stack a bisect stack (patches/stacks/, scripts/patch-index.py --stacks) -
# plus the provenance note.
stack=("${STACK:-$repo/patches/RELEASE-STACK.txt}")
[[ -f "${stack[0]}" ]] || die "no stack file ${stack[0]}"
stackname="$(basename "${stack[0]}")"
n=0
while read -r name; do
    [[ "$name" =~ ^#.*$ || -z "$name" ]] && continue
    [[ -f "$repo/patches/$name" ]] || die "$stackname lists missing patches/$name"
    cp "$repo/patches/$name" "$work/bundle/patches/"
    n=$((n + 1))
done < "${stack[0]}"
cp "$repo/patches/PATCHES.md" "$work/bundle/patches/"
# The index of every patch file, so a reader of the bundle can see what each one is for and
# what it depends on without the rest of the repository (scripts/patch-index.py writes it).
[[ -f "$repo/patches/INDEX.md" ]] && cp "$repo/patches/INDEX.md" "$work/bundle/patches/"
cp "${stack[0]}" "$work/bundle/$stackname"
echo "$n patches staged"

# 3. install the bundle into a detached branch at the base and hash the result.
g() { git -C "$tree" "$@"; }
head_before="$(g rev-parse HEAD)"
cleanup() {
    g reset -q >/dev/null 2>&1 || true
    g reset --hard -q >/dev/null 2>&1 || true
    # intent-to-add files become untracked on reset and would survive into the
    # next run and fail the next 0901 apply with "already exists"
    g clean -qfd >/dev/null 2>&1 || true
    g checkout -q "$head_before" 2>/dev/null || true
    g branch -D "release-bundlecheck" >/dev/null 2>&1 || true
}
trap cleanup EXIT
g checkout -q -b release-bundlecheck "$base"
g reset --hard "$base" >/dev/null
( shopt -s nullglob   # an empty (clean) stack applies nothing
  for p in "$work/bundle"/patches/0*.patch; do
      g apply --check "$p" || die "$(basename "$p") does not apply to $base with plain git apply"
      g apply "$p"
  done )
# `git apply` leaves a patch's new files untracked (0901 creates
# u_gralloc_aimapper.c), and git diff - base or --line - skips untracked
# files, so the fresh file was invisible to both hashes and the android
# --line check reported a 619-line difference for the file the bundle did
# install.  Intent-to-add keeps the content out of every hash while making
# the paths diffable.
g add -N . >/dev/null 2>&1 || true
applied_hash=$(g diff "$base" | sha256sum | cut -d' ' -f1)
changed_files=$(g diff --name-only "$base" | sed 's/^/  /')
changed=$(g diff --name-only "$base" | wc -l)
if [[ -n "$LINE" ]]; then
    delta=$(g diff "$LINE" | wc -l)
    [[ "$delta" == "0" ]] || die "the re-applied tree differs from $LINE in $delta lines - the bundle is not the built driver"
fi
cleanup; trap - EXIT

# 4. the driver zip: the library and the driver-manager metadata, nothing else.
#
# Releases through p65 also carried freedreno_icd.json, README.txt and SHA256SUMS; on
# 2026-12-04 the zip was cut to the two files an installer reads (docs/release.md). A
# manual VK_DRIVER_FILES install writes the six-line ICD json itself - the shape is in
# docs/build.md - and checks the .so against the hash the release notes carry.
cp "$so" "$work/driver/libvulkan_freedreno.so"
# The two artefact classes differ in libc and in the kernel driver, and this file is what a driver
# manager reads to know which one it is installing, so the description is chosen by class.
if [[ "$CLASS" == android ]]; then
    class_label="A7xx Android"
    class_desc="Turnip A7xx Android/Bionic, KGSL KMD. Mesa ${ver} (${base:0:9}) plus the patch stack of $stackname. Built by scripts/build-turnip-android.sh (container clang, NDK r29 sysroot, api 35). Not executed on a device by the builder - the release notes say what was and was not checked."
else
    class_label="A7xx Linux"
    class_desc="Turnip A7xx Linux/glibc, MSM KMD. Mesa ${ver} (${base:0:9}) plus the patch stack of $stackname. NOT an Android/Bionic build."
fi
cat > "$work/driver/meta.json" <<META
{
  "schemaVersion": 1,
  "name": "Turnip ${ver} + ${pfx} (${class_label})",
  "description": "${class_desc}",
  "author": "keks2293",
  "packageVersion": "1",
  "vendor": "Mesa",
  "driverVersion": "Vulkan ${VULKAN}",
  "minApi": 28,
  "libraryName": "libvulkan_freedreno.so"
}
META

so_hash=$(sha256sum "$work/driver/libvulkan_freedreno.so" | cut -d' ' -f1)

# zip is not installed everywhere on this device's build hosts; python ships everywhere.
python3 - "$work" "$zipname" <<'PY'
import os, sys, zipfile
work, name = sys.argv[1], sys.argv[2]
src = os.path.join(work, "driver")
with zipfile.ZipFile(os.path.join(work, name), "w", zipfile.ZIP_DEFLATED) as z:
    for f in sorted(os.listdir(src)):
        z.write(os.path.join(src, f), f)
PY

# 5. HOW-TO-APPLY.txt with the numbers measured above, then the bundle itself.
# An empty stack (the clean bisect artefact) gets its own wording: a paragraph about files
# that are not in the bundle, ending in "Every one of them", would be a lie either way.
if [[ "$n" == "0" ]]; then
    stackpara="This bundle carries no patch files: this release is the base tree itself, a clean
bisect artefact, so the loop above applies nothing. patches/PATCHES.md and patches/INDEX.md
describe the full release set, none of which is in this library; clean.txt is the empty
list, kept so the bundle has the same shape as the other artefacts of the series. The
applied tree is the base commit, ${changed} files changed."
    filespara=""
else
    stackpara="${stackname} is the ${n}-file stack, which is what the shipped library was built
from; patches/INDEX.md says what each file does, which subsystem it touches and what it
needs from another patch. Every one of them passes \`git apply --check\` on the base commit
above: the loop needs no --3way and no fuzz, and it changes ${changed} files. The loop
applies the files in sorted order; that order was the one checked against the build branch
on $(date -u +%Y-%m-%d), and ${stackname} lists the files in the order their commits sit in
that branch."
    filespara="
The files the stack changes:
${changed_files}
"
fi
cat > "$work/bundle/HOW-TO-APPLY.txt" <<TXT
Base: mesa ${base} (VERSION ${ver})

  git clone https://gitlab.freedesktop.org/mesa/mesa.git && cd mesa
  git checkout ${base}
  for p in patches/0*.patch; do git apply --check "\$p" && git apply "\$p"; done

$stackpara

The sha256 of \`git diff ${base}\` identifies the applied tree exactly. Re-applying this
bundle into this repository's clone of the base commit on $(date -u +%Y-%m-%d) gives:

  ${applied_hash}$(if [[ "$n" == "0" ]]; then echo " (the hash of an empty diff: the base tree, unchanged)"; fi)
$(if [[ -n "$LINE" ]]; then echo "and that tree is identical to the branch the library was built from
(\`git diff ${LINE}\` empty), so rebuilding from these patches reproduces the shipped
driver's source, not something close to it."; fi)
$filespara
Build (release, freedreno only, msm KMD):
  meson setup build --buildtype=release -Dvulkan-drivers=freedreno \\
    -Dfreedreno-kmds=msm -Dgallium-drivers= -Dllvm=disabled
  ninja -C build src/freedreno/vulkan/libvulkan_freedreno.so

The library of this release: sha256
  ${so_hash}

Not in this bundle: the three ArmadOS device-image patches (0001-0003) live in
patches/armada/ in the repository and are substituted into a distro's mesa spec, not into
a Turnip release; the Mesa 26.2.3 form of 0002 stays there for the same reason.

Verify the patches on their own:
  sha256sum -c SHA256SUMS-patches

Source, measurements, the test and the build rules:
  https://github.com/keks2293/turnip-patches, docs/release.md for how a release is made here.
TXT

( cd "$work/bundle" && shopt -s nullglob && { for p in patches/*.patch; do sha256sum "$p"; done
    sha256sum patches/PATCHES.md patches/INDEX.md "$stackname"; } > SHA256SUMS-patches )
( cd "$work/bundle" && tar czf "$work/$bundle" . )

echo
echo "zip     $work/$zipname"
echo "bundle  $work/$bundle"
echo "so      ${so_hash}"
echo "applied ${applied_hash}  (${changed} files)"
echo
echo "then, from $work:"
echo "  git tag -a ${ver}-${pfx} -m 'Turnip ${ver}, patch stack ${pfx}' <commit>"
echo "  git push origin ${ver}-${pfx}"
echo "  gh release create ${ver}-${pfx} --repo keks2293/turnip-patches \\"
echo "      --title 'Turnip ${ver} + ${pfx} (Adreno A7xx)' \\"
echo "      --notes-file <notes.md> \\"
echo "      $work/$zipname#${zipname} $work/$bundle"
