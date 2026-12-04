#!/bin/bash
# Generate a740-rp-*-spv.h from the matching a740-rp-*.glsl files (run in the
# glslang container), same convention as gen-lrz-tile-spv.sh.
#
#   podman run --rm -v /var/home/armada/opencode/turnip-patches/tests:/work:Z \
#       localhost/mesa-build-fedora44-wsi-glslang-vulkan \
#       bash /repo/scripts/gen-rp-spv.sh
#
# --target-env vulkan1.1 is explicit because a740-rp-light-frag.glsl uses a
# combined image sampler, which the Vulkan SPIR-V environment only allows from
# that version on.
set -euxo pipefail
cd /work

for src in a740-rp-vert a740-rp-vert-vary a740-rp-mesh-vert a740-rp-mesh-vert-vary \
           a740-rp-mesh-vert-heavy \
           a740-rp-null-frag a740-rp-gbuf-frag \
           a740-rp-light-frag a740-rp-tonemap-frag a740-rp-blend-frag; do
    stage=frag
    case "$src" in
        *-vert*) stage=vert ;;
    esac
    sym=$(echo "$src" | tr '-' '_')
    glslangValidator -S "$stage" --target-env vulkan1.1 "$src.glsl" \
        -o "/tmp/$src.spv"
    {
        echo "/* Generated: glslangValidator -S $stage --target-env vulkan1.1 $src.glsl (do not edit). */"
        echo "static const uint32_t ${sym}_spv[] = {"
        od -A n -t u4 -v "/tmp/$src.spv" | tr -s ' \t' ' ' | sed 's/^ //; s/ $//; s/ /, /g; s/$/,/' | sed '$ s/,$//'
        echo "};"
    } > "/work/${src}-spv.h"
    head -2 "/work/${src}-spv.h"
    wc -c "/work/${src}-spv.h"
done
