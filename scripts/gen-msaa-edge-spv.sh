#!/bin/bash
# Generate a740-msaa-edge-{vert,frag}-spv.h from the matching .glsl files (run in the
# glslang container), same convention as gen-tile-resolve-spv.sh.
#
#   podman run --rm -v /var/home/armada/opencode/turnip-patches/tests:/work:Z \
#       -v /var/home/armada/opencode/turnip-patches:/repo:Z \
#       localhost/mesa-build-fedora44-wsi-glslang-vulkan \
#       bash /repo/scripts/gen-msaa-edge-spv.sh
set -euxo pipefail
cd /work

for src in a740-msaa-edge-vert a740-msaa-edge-frag; do
    stage=frag
    case "$src" in
        *-vert) stage=vert ;;
    esac
    sym=$(echo "$src" | tr '-' '_')
    glslangValidator -S "$stage" --target-env vulkan1.1 "$src.glsl" -o "/tmp/$src.spv"
    {
        echo "/* Generated: glslangValidator -S $stage --target-env vulkan1.1 $src.glsl (do not edit). */"
        echo "static const uint32_t ${sym}_spv[] = {"
        od -A n -t u4 -v "/tmp/$src.spv" | tr -s ' \t' ' ' | sed 's/^ //; s/ $//; s/ /, /g; s/$/,/' | sed '$ s/,$//'
        echo "};"
    } > "/work/${src}-spv.h"
    head -2 "/work/${src}-spv.h"
    wc -c "/work/${src}-spv.h"
done
