#!/bin/bash
# Android/Bionic build of turnip: the driver that loads in an Android Vulkan loader.
#
# This is a different artefact class from build-turnip-mesa27.sh, not a variant of it:
#   * Bionic instead of glibc, so the kernel-driver side is KGSL (`-Dfreedreno-kmds=kgsl`) -
#     Android ships KGSL, our Linux builds use MSM, and the two are compile-time choices;
#   * `-Dplatforms=android -Dandroid-stub=true`, which is what pulls in the AHB/gralloc WSI and
#     the code of patches/android/*. Without those options the gralloc and AHB-usage hunks are
#     not even compiled, which is why adding those patches to a Linux build changes nothing.
#
# The compiler is the container's aarch64 clang, not the NDK's: the NDK ships its clang only as
# linux-x86_64 and FEX does not work inside a podman container (see image-build/
# Containerfile.android-cross). The NDK is mounted read-only and supplies the sysroot, the Bionic
# headers and the android builtins. Consequence worth knowing: this library is NOT the same
# compiler as StevenMXZ's published artefact, so a behaviour difference between the two is not
# evidence about a patch until the toolchain is controlled for.
#
# Unlike upstream's recipe this build is not stripped: docs/release.md keeps symbols so a crash
# report can become a stack trace, and the loader does not care about the size.
#
# Usage: build-turnip-android.sh <stack-file> <slug> [ndk-dir]
#   stack file  patches-relative (or absolute) list, applied in order onto $BASE
#   slug        names the branch (android-<slug>), the build dir and out/android-<slug>/
set -euo pipefail
REPO=/var/home/armada/opencode/turnip-patches
# The same shared worktree the bisect rounds use: a second checkout is ~900 MB of sources and
# nothing here runs in parallel, so the artefact classes take turns in one tree.
TREE=${TREE:-/var/home/armada/opencode/mesa27-bisect}
BASE=${BASE:-adb5358d556}
BUILD=${BUILD:-/tmp/opencode/android-build}
OUTROOT=${OUTROOT:-/var/home/armada/opencode/out}
IMG=localhost/mesa-build-fedora44-android-cross
stack="$1"; slug="$2"
# An absolute stack path is accepted as well, so scripts/stack-compose.sh can hand over a
# composed list without a copy being placed in the repository.
[[ "$stack" = /* ]] && STACK_FILE="$stack" || STACK_FILE="$REPO/$stack"
[[ -f "$STACK_FILE" ]] || { echo "no stack file $STACK_FILE" >&2; exit 1; }
NDKROOT=${3:-/var/home/armada/opencode/android-ndk-r29}/toolchains/llvm/prebuilt/linux-x86_64
[[ -d "$NDKROOT/sysroot/usr/include/android" ]] || { echo "no NDK sysroot at $NDKROOT" >&2; exit 1; }

# 1. the tree state: base + the stack, committed, so a later diff can compare against it.
cd "$TREE"
git checkout -f "$BASE" -q; git clean -qdf
while read -r name; do
    [[ "$name" =~ ^#.*$ || -z "$name" ]] && continue
    git apply "$REPO/patches/$name"
done < "$STACK_FILE"
git add -A
git -c user.name="Ruslan Mitkov" -c user.email="rusik2293@gmail.com" \
    commit -qm "android stack $slug ($(grep -c '\.patch$' "$STACK_FILE") patches on $BASE)" || true
sha="$(git rev-parse HEAD)"
git branch -f "android-$slug" HEAD
echo "tree $slug at $sha"

# 2. the cross files, rewritten every run: the paths inside them are the container's view
#    (/ndk, /out), because meson runs there and would otherwise test for a clang that exists
#    only on the host. The API level is the highest one the NDK has a clang wrapper for; it is
#    also what -Dplatform-sdk-version builds against.
API=""
for candidate in 36 35 34 33; do
    [[ -e "$NDKROOT/bin/aarch64-linux-android${candidate}-clang" ]] && { API=$candidate; break; }
done
[[ -n "$API" ]] || { echo "no aarch64 clang wrapper in $NDKROOT/bin" >&2; exit 1; }
echo "android api $API"
# Mesa's -Dplatform-sdk-version and the compiler's target API are two knobs, and upstream's
# recipe does not set them to the same number: it compiles with the highest wrapper its NDK
# has (36, else 35, else 34) and passes -Dplatform-sdk-version=36 unconditionally. NDK r29 has
# no API 36 wrapper and no 36 platform in the sysroot (checked: wrappers and sysroot both stop
# at 35), so with r29 their compiler target is 35 as well and only the meson switch differs.
# SDK defaults to the target API; set SDK=36 to match a published artefact, which is what
# results/android-both.log records it against.
SDK=${SDK:-$API}
echo "android platform sdk $SDK"
rm -rf "$BUILD"; mkdir -p "$BUILD"
cat > "$BUILD/android-aarch64.txt" <<EOF
[binaries]
c = '/opt/android-bin/android-clang'
cpp = '/opt/android-bin/android-clang++'
c_ld = '@LLD@'
cpp_ld = '@LLD@'
ar = 'ar'
strip = 'strip'
readelf = 'readelf'
[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF
cat > "$BUILD/native.txt" <<EOF
[binaries]
c = 'gcc'
cpp = 'g++'
ar = 'ar'
strip = 'strip'
[build_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF

#    clang takes -fuse-ld=<flavor or absolute path>, and meson turns c_ld into
#    -fuse-ld=<value>, so the placeholder is filled with the absolute path of the container's
#    lld by the container script (a bare name in PATH is rejected as an invalid flavor).

# 3. build, in the cross image. The repo is mounted read-only so the container half of the
#    recipe is this repository's file, not a quoted string (an apostrophe in such a string
#    truncates it silently, which is how the first two rounds of this script failed).
podman run --rm -v "$TREE":/src:Z -v "$BUILD":/out:Z -v "$NDKROOT":/ndk:ro,Z \
    -v "$REPO/scripts":/recipe:ro,Z \
    -e "MESA_GIT_SHA1_OVERRIDE=$sha" -e "WANT=${sha:0:10}" \
    -e "API=$API" -e "SDK=$SDK" -e "ANDROID_API=$API" \
    "$IMG" bash /recipe/build-turnip-android-container.sh

# 4. the artefact.
mkdir -p "$OUTROOT/android-$slug"
so="$OUTROOT/android-$slug/libvulkan_freedreno.so"
cp "$BUILD/libvulkan_freedreno.so" "$so"
echo "so  android-$slug: $(sha256sum "$so" | cut -d' ' -f1)"
df -h /var /tmp | tail -2
echo "BUILT android-$slug"
