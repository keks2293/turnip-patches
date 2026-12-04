#!/bin/bash
# Generate a740-nv12-*-spv.h from the matching .glsl files (run in the glslang
# container), same convention as gen-tile-resolve-spv.sh.
#
#   podman run --rm -v /var/home/armada/opencode/turnip-patches:/repo:z \
#       -w /repo/tests localhost/mesa-build-fedora44-wsi-glslang-vulkan \
#       bash /repo/scripts/gen-nv12-spv.sh
#
# --target-env vulkan1.1: the shaders use #version 310 es with usampler2D,
# which needs SPIR-V 1.3.
set -euxo pipefail
cd "$(dirname "$0")/../tests"

for src in a740-nv12-vert a740-nv12-y-frag a740-nv12-uv-frag; do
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
    } > "${src}-spv.h"
    head -2 "${src}-spv.h"
    wc -c "${src}-spv.h"
done
