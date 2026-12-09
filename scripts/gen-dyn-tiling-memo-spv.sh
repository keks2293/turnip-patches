#!/bin/bash
# Generate a740-dyn-tiling-memo-{vert,frag}-spv.h from the matching .glsl files
# (run in the glslang container, same convention as gen-cmd-cost-spv.sh).
set -euxo pipefail
cd /work
for stage in vert frag; do
    # The files are named *.glsl, so glslang has to be told the stage.
    glslangValidator -S "${stage}" -V "a740-dyn-tiling-memo-${stage}.glsl" -o "/tmp/a740-dyn-tiling-memo-${stage}.spv"
    {
        echo "/* Generated: glslangValidator -V a740-dyn-tiling-memo-${stage}.glsl (do not edit). */"
        echo "static const uint32_t a740_dyn_tiling_memo_${stage}_spv[] = {"
        od -A n -t u4 -v "/tmp/a740-dyn-tiling-memo-${stage}.spv" | tr -s ' \t' ' ' | sed 's/^ //; s/ $//; s/ /, /g; s/$/,/' | sed '$ s/,$//'
        echo "};"
    } > "/work/a740-dyn-tiling-memo-${stage}-spv.h"
    head -2 "/work/a740-dyn-tiling-memo-${stage}-spv.h"
    wc -l "/work/a740-dyn-tiling-memo-${stage}-spv.h"
done
