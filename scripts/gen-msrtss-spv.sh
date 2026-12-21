#!/bin/bash
# Generate a740-msrtss-bench-{vert,frag}-spv.h from the matching .glsl files
# (run in the glslang container, same convention as gen-cmd-cost-spv.sh).
#
#   podman run --rm -v /var/home/armada/opencode/turnip-patches/tests:/work:Z \
#       -v /var/home/armada/opencode/turnip-patches:/repo:Z \
#       localhost/mesa-build-fedora44-wsi-glslang-vulkan \
#       bash /repo/scripts/gen-msrtss-spv.sh
set -euxo pipefail
cd /work
for stage in vert frag; do
    # The files are named *.glsl, so glslang has to be told the stage.
    glslangValidator -S "${stage}" -V "a740-msrtss-bench-${stage}.glsl" -o "/tmp/a740-msrtss-bench-${stage}.spv"
    {
        echo "/* Generated: glslangValidator -V a740-msrtss-bench-${stage}.glsl (do not edit). */"
        echo "static const uint32_t a740_msrtss_bench_${stage}_spv[] = {"
        od -A n -t u4 -v "/tmp/a740-msrtss-bench-${stage}.spv" | tr -s ' \t' ' ' | sed 's/^ //; s/ $//; s/ /, /g; s/$/,/' | sed '$ s/,$//'
        echo "};"
    } > "/work/a740-msrtss-bench-${stage}-spv.h"
    head -2 "/work/a740-msrtss-bench-${stage}-spv.h"
    wc -l "/work/a740-msrtss-bench-${stage}-spv.h"
done