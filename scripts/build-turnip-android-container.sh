#!/bin/bash
# The container half of scripts/build-turnip-android.sh: meson, ninja, and the identity checks
# a Bionic artefact has to pass. It lives in its own file because the whole thing runs inside
# `podman run ... bash -c`, where an apostrophe in a comment silently truncates the script.
#
# Environment (set by the caller):
#   API   the Android API level the wrappers target (also -Dplatform-sdk-version)
#   WANT  the first 10 characters of the tree commit, expected in the baked git sha string
set -euo pipefail

# Toolchain probe first: the container clang against the libc++ headers of the NDK, the Bionic
# headers the android patches include, and a link of a shared object. Cheaper to fail here than
# an hour into ninja, and it checks that the sysroot mount and the builtins symlink work.
printf '#include <android/native_window.h>\n#include <android/hardware_buffer.h>\n#include <android/dlext.h>\n#include <memory>\n#include <vector>\nextern "C" int probe(void) __attribute__((visibility("default")));\nint probe(void) { std::vector<int> v; v.push_back(7); AHardwareBuffer_Desc d{}; (void)d; android_dlextinfo e{}; (void)e; return *v.begin(); }\n' > /tmp/probe.cpp
/opt/android-bin/android-clang++ -fPIC -shared /tmp/probe.cpp -o /tmp/probe.so \
    -fuse-ld=lld -fno-exceptions -static-libstdc++
readelf -h /tmp/probe.so | grep -q AArch64 || { echo "probe is not AArch64"; exit 1; }
echo "android cross probe ok"

LLD=$(command -v ld.lld) || { echo "no ld.lld in the image"; exit 1; }
sed -i "s|@LLD@|$LLD|" /out/android-aarch64.txt

meson setup /out/build /src \
    --cross-file /out/android-aarch64.txt --native-file /out/native.txt \
    --prefix=/out/install --libdir lib \
    --buildtype=release -Dstrip=false \
    -Dplatforms=android -Dplatform-sdk-version="$SDK" -Dandroid-stub=true \
    -Degl=disabled -Dandroid-libbacktrace=disabled -Dvideo-codecs= \
    -Dopengl=false -Dgallium-drivers= -Dvulkan-drivers=freedreno \
    -Dfreedreno-kmds=kgsl -Dvulkan-beta=true -Dvulkan-layers= \
    -Dshared-glapi=disabled -Dllvm=disabled -Dvalgrind=disabled \
    -Dlibunwind=disabled -Dbuild-tests=false

# The identity header has to be regenerated for this tree: ninja treats the generator as restat
# and would otherwise keep a header from a previous round (docs/build.md).
rm -f /out/build/src/git_sha1.h
ninja -C /out/build -j2 src/freedreno/vulkan/libvulkan_freedreno.so

SO=/out/build/src/freedreno/vulkan/libvulkan_freedreno.so
# Every test below is `grep < file`, not `strings $SO | grep -q`: grep -q exits at the first
# match, strings then dies of SIGPIPE, and under `set -o pipefail` that 141 reads as a failed
# check (it killed the first artefact round after a clean link).
strings "$SO" > /tmp/so.strings

readelf -h "$SO" | grep -q "Machine:.*AArch64" || { echo "not AArch64"; exit 1; }
if readelf --dyn-syms "$SO" | grep -q GLIBC_; then
    echo "glibc versioned symbols in an Android build"; exit 1
fi
if nm -D --undefined-only "$SO" | grep -q drmGetVersion; then
    echo "NOT a kgsl build: libdrm is referenced"; exit 1
fi
grep -q "kgsl-3d0" /tmp/so.strings || { echo "no KGSL device path: not a KGSL driver"; exit 1; }
grep -q "git-$WANT" /tmp/so.strings || { echo "git_sha1 NOT baked: $WANT"; exit 1; }
# The loader handle Android gives a driver is the hw_module_t exported as HMI: for an Android
# build Mesa links with src/vulkan/vulkan-android.sym instead of src/vulkan/vulkan.sym, so the
# three desktop ICD entry points (vk_icdGetInstanceProcAddr and friends) are deliberately NOT
# exported here. A driver that cannot be opened is the failure this catches.
nm -D --defined-only "$SO" | grep -q " D HMI\| T HMI" \
    || { echo "no HMI hw_module export: an Android loader cannot open this"; exit 1; }
cp "$SO" /out/libvulkan_freedreno.so
echo "built: android api $API, kgsl, HMI exported, git-$WANT"
