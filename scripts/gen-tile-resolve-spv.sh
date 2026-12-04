#!/bin/bash
# Generate a740-tile-resolve-*-spv.h from the matching .glsl files (run in the glslang
# container), same convention as gen-rp-spv.sh.
#
#   podman run --rm -v /var/home/armada/opencode/turnip-patches/tests:/work:Z \
#       localhost/mesa-build-fedora44-wsi-glslang-vulkan \
#       bash /repo/scripts/gen-tile-resolve-spv.sh
#
# --target-env vulkan1.1 is explicit: the shaders use #version 310 es with a
# push-constant block and a usampler2D, which need SPIR-V 1.3.
set -euxo pipefail
cd /work

for src in a740-tile-resolve-vert a740-tile-resolve-gen-frag a740-tile-resolve-mix-frag; do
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
