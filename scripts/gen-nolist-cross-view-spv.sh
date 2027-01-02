#!/bin/bash
# Generate tests/a740-nolist-cross-view-spv.h from the six compute shaders
# (run in the glslang container):
#   podman run --rm -v /var/home/armada/opencode/turnip-patches:/repo:z \
#       -w /repo/tests localhost/mesa-build-fedora44-wsi-glslang-vulkan \
#       bash /repo/scripts/gen-nolist-cross-view-spv.sh
set -euxo pipefail
cd "$(dirname "$0")/../tests"
out=a740-nolist-cross-view-spv.h
{
    echo "/* Generated: glslangValidator -S comp --target-env vulkan1.1 (do not edit). */"
    echo "#pragma once"
    echo "#include <stdint.h>"
} > "$out"
for src in a740-nolist-cross-view-u1 a740-nolist-cross-view-u2 \
           a740-nolist-cross-view-u4 a740-nolist-cross-view-i1 \
           a740-nolist-cross-view-f4 a740-nolist-cross-view-f8; do
    glslangValidator -S comp --target-env vulkan1.1 "$src.comp" -o "/tmp/$src.spv"
    sym="${src//-/_}_spv"
    {
        echo "static const uint32_t $sym[] = {"
        od -A n -t u4 -v "/tmp/$src.spv" | tr -s ' \t' ' ' | sed 's/^ //; s/ $//; s/ /, /g; s/$/,/' | sed '$ s/,$//'
        echo "};"
    } >> "$out"
done
head -4 "$out"
wc -c "$out"
