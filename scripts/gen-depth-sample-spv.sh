#!/bin/bash
# Generate a740-depth-sample-comp-spv.h from the matching .comp (run in the
# glslang container, same convention as gen-tile-resolve-spv.sh).
#
#   podman run --rm -v /var/home/armada/opencode/turnip-patches/tests:/work:Z \
#       localhost/mesa-build-fedora44-wsi-glslang-vulkan \
#       bash /repo/scripts/gen-depth-sample-spv.sh
set -euxo pipefail
cd /work

glslangValidator -S comp --target-env vulkan1.1 a740-depth-sample.comp -o /tmp/a740-depth-sample.spv
{
    echo "/* Generated: glslangValidator -S comp --target-env vulkan1.1 a740-depth-sample.comp (do not edit). */"
    echo "static const uint32_t a740_depth_sample_comp_spv[] = {"
    od -A n -t u4 -v /tmp/a740-depth-sample.spv | tr -s ' \t' ' ' | sed 's/^ //; s/ $//; s/ /, /g; s/$/,/' | sed '$ s/,$//'
    echo "};"
} > /work/a740-depth-sample-comp-spv.h
head -2 /work/a740-depth-sample-comp-spv.h
wc -c /work/a740-depth-sample-comp-spv.h
