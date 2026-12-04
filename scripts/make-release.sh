#!/bin/bash
# Assemble the two release assets: the driver zip and the source bundle.
#
#   scripts/make-release.sh <so> <mesa-tree> <base-sha> <level> [options]
#     --line <ref>     the ship line in <mesa-tree>; the re-applied tree must equal it
#     --work <dir>     staging directory (default /tmp/opencode/release-p<level>)
#     --sparse <text>  what the sparse/layout suite said, with the log path
#     --cts <text>     what the targeted CTS run said, with the log path
#     --vulkan <ver>   Vulkan version the built library reports (vulkaninfo --summary)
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

LINE="" WORK="" SPARSE="not recorded for this release" CTS="not recorded for this release" VULKAN="1.4"
APIVER="1.4.368"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --line) LINE="$2"; shift 2 ;;
        --work) WORK="$2"; shift 2 ;;
        --sparse) SPARSE="$2"; shift 2 ;;
        --cts) CTS="$2"; shift 2 ;;
        --vulkan) VULKAN="$2"; shift 2 ;;
        --apiver) APIVER="$2"; shift 2 ;;
        *) die "unknown option $1" ;;
    esac
done

repo="$(cd "$(dirname "$0")/.." && pwd)"
[[ -f "$so" ]] || die "no library at $so"
[[ -f "$tree/VERSION" ]] || die "$tree has no VERSION file"
ver="$(tr -d '[:space:]' < "$tree/VERSION")"
work="${WORK:-/tmp/opencode/release-p${level}}"
zipname="Turnip_${ver}_p${level}.zip"
bundle="turnip-p${level}-source-bundle.tar.gz"

# 1. no measurement code in the source the library came from.
knobs=$(grep -rl 'TU_IMG_INV\|TU_B2I_SYNC\|TU_DBG_RM_HIST' "$tree/src/freedreno/" 2>/dev/null || true)
[[ -z "$knobs" ]] || die "measurement code in the tree, refusing to release: $knobs"

rm -rf "$work"; mkdir -p "$work/driver" "$work/bundle/patches"

# 2. stage the bundle: exactly the files of RELEASE-STACK.txt, plus the provenance note.
stack=("$repo/patches/RELEASE-STACK.txt")
[[ -f "${stack[0]}" ]] || die "no patches/RELEASE-STACK.txt; run scripts/dump-patch-stack.py first"
n=0
while read -r name; do
    [[ "$name" =~ ^#.*$ || -z "$name" ]] && continue
    [[ -f "$repo/patches/$name" ]] || die "RELEASE-STACK lists missing patches/$name"
    cp "$repo/patches/$name" "$work/bundle/patches/"
    n=$((n + 1))
done < "${stack[0]}"
cp "$repo/patches/PATCHES.md" "$work/bundle/patches/"
# The index of every patch file, so a reader of the bundle can see what each one is for and
# what it depends on without the rest of the repository (scripts/patch-index.py writes it).
[[ -f "$repo/patches/INDEX.md" ]] && cp "$repo/patches/INDEX.md" "$work/bundle/patches/"
cp "${stack[0]}" "$work/bundle/RELEASE-STACK.txt"
echo "$n patches staged"

# 3. install the bundle into a detached branch at the base and hash the result.
g() { git -C "$tree" "$@"; }
head_before="$(g rev-parse HEAD)"
cleanup() {
    g reset --hard >/dev/null 2>&1 || true
    g checkout -q "$head_before" 2>/dev/null || true
    g branch -D "release-bundlecheck" >/dev/null 2>&1 || true
}
trap cleanup EXIT
g checkout -q -b release-bundlecheck "$base"
g reset --hard "$base" >/dev/null
( for p in "$work/bundle"/patches/0*.patch; do
      g apply --check "$p" || die "$(basename "$p") does not apply to $base with plain git apply"
      g apply "$p"
  done )
applied_hash=$(g diff "$base" | sha256sum | cut -d' ' -f1)
changed_files=$(g diff --name-only "$base" | sed 's/^/  /')
changed=$(g diff --name-only "$base" | wc -l)
if [[ -n "$LINE" ]]; then
    delta=$(g diff "$LINE" | wc -l)
    [[ "$delta" == "0" ]] || die "the re-applied tree differs from $LINE in $delta lines - the bundle is not the built driver"
fi
cleanup; trap - EXIT

# 4. the driver zip.
cp "$so" "$work/driver/libvulkan_freedreno.so"
cat > "$work/driver/freedreno_icd.json" <<ICD
{
    "file_format_version": "1.0.1",
    "ICD": {
        "library_path": "./libvulkan_freedreno.so",
        "api_version": "${APIVER}",
        "library_arch": "64"
    }
}
ICD
cat > "$work/driver/meta.json" <<META
{
  "schemaVersion": 1,
  "name": "Turnip ${ver} +p${level} (A7xx Linux)",
  "description": "Turnip A7xx Linux/glibc, MSM KMD. Mesa ${ver} (${base:0:9}) plus the patch stack of patches/RELEASE-STACK.txt. NOT an Android/Bionic build.",
  "author": "keks2293",
  "packageVersion": "1",
  "vendor": "Mesa",
  "driverVersion": "Vulkan ${VULKAN}",
  "minApi": 28,
  "libraryName": "libvulkan_freedreno.so"
}
META

so_hash=$(sha256sum "$work/driver/libvulkan_freedreno.so" | cut -d' ' -f1)

cat > "$work/driver/README.txt" <<TXT
Turnip ${ver} + patch level ${level} for Adreno A7xx (Linux/glibc, MSM kernel driver)

  library   libvulkan_freedreno.so   sha256 ${so_hash:0:12} (full: ${so_hash})
  base      Mesa ${ver} @ ${base}
  checks    sparse and layout suite: ${SPARSE}
            targeted Vulkan CTS: ${CTS}
  source    https://github.com/keks2293/turnip-patches  (tag ${ver}-p${level} -> the tag page)

This is a desktop Linux build for aarch64 (glibc). It is not an Android build and
it will not load under Bionic. The kernel driver it talks to is MSM (/dev/dri/renderD*),
not KGSL.

Install - point the Vulkan loader at this directory, nothing is written to /usr:

  export VK_DRIVER_FILES=/path/to/this/directory/freedreno_icd.json
  vulkaninfo --summary | grep -E 'deviceName|driverInfo'

driverInfo should name Mesa ${ver} and the patched library must be the one listed by
vulkaninfo under "deviceName ... Turnip". If vkEnumeratePhysicalDevices returns zero
devices, the MSM node is missing or the loader is still reading the system ICD.
vulkaninfo reports "driverVersion 26.99.99" for a 27.0.0-devel tree - that is Mesa's own
numbering of a development branch, not a different driver.

What the patches do, in one line each: the full list with the measurement behind each
number is in the repository (patches/INDEX.md, and the header of every patch file in the
source bundle). The stack covers image layout for mutable-format images, UBWC compatibility
classes, the sparse-residency hole that let a linear image be addressed as tiled, a set of
per-region and per-layer hoists in the clear/copy/store paths, and the render-mode
estimator changes (tile-replay charge, read-modify-write credit, small-pass decision).

Known limits, stated plainly:

  - the estimator decides by a bandwidth model, not by measured device timings; on this
    device it moved GPU time by single-digit percents on targeted workloads, and the frame
    time of a real game is dominated by clock ramping (docs/fdperf-a7xx.md), so no game
    FPS number is claimed here;
  - a8xx (A830 and friends) is not supported by this build and not tested by it;
  - VK_EXT_device_generated_commands is not in this stack.

Verify: sha256sum -c SHA256SUMS
TXT

( cd "$work/driver" && sha256sum libvulkan_freedreno.so freedreno_icd.json meta.json README.txt > SHA256SUMS )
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
cat > "$work/bundle/HOW-TO-APPLY.txt" <<TXT
Base: mesa ${base} (VERSION ${ver})

  git clone https://gitlab.freedesktop.org/mesa/mesa.git && cd mesa
  git checkout ${base}
  for p in patches/0*.patch; do git apply --check "\$p" && git apply "\$p"; done

patches/ is the ${n}-file stack, which is what the shipped library was built from;
patches/INDEX.md says what each file does, which subsystem it touches and what it needs from
another patch. Every
one of them passes \`git apply --check\` on the base commit above: the loop needs no
--3way and no fuzz, and it changes ${changed} files. The loop applies the files in sorted
order; that order was the one checked against the build branch on $(date -u +%Y-%m-%d),
and RELEASE-STACK.txt lists the files in the order their commits sit in that branch.

The sha256 of \`git diff ${base}\` identifies the applied tree exactly. Re-applying this
bundle into this repository's clone of the base commit on $(date -u +%Y-%m-%d) gives:

  ${applied_hash}
$(if [[ -n "$LINE" ]]; then echo "and that tree is identical to the branch the library was built from
(\`git diff ${LINE}\` empty), so rebuilding from these patches reproduces the shipped
driver's source, not something close to it."; fi)

The files the stack changes:
${changed_files}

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

( cd "$work/bundle" && sha256sum patches/*.patch patches/PATCHES.md patches/INDEX.md RELEASE-STACK.txt > SHA256SUMS-patches )
( cd "$work/bundle" && tar czf "$work/$bundle" . )

echo
echo "zip     $work/$zipname"
echo "bundle  $work/$bundle"
echo "so      ${so_hash}"
echo "applied ${applied_hash}  (${changed} files)"
echo
echo "then, from $work:"
echo "  git -C $tree tag -a ${ver}-p${level} -m 'Turnip ${ver}, patch stack p${level}' <commit>"
echo "  git -C $tree push <github-remote> ${ver}-p${level}"
echo "  gh release create ${ver}-p${level} --repo keks2293/turnip-patches \\"
echo "      --title 'Turnip ${ver} + patch stack p${level} (Adreno A7xx)' \\"
echo "      --notes-file <notes.md> \\"
echo "      $work/$zipname#${zipname} $work/$bundle"
