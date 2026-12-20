#!/bin/bash
# Generate a740-offset-wrap-comp-spv.h from the matching .glsl file
# (run in the glslang container, same convention as gen-lrz-tile-spv.sh).
set -euxo pipefail
cd /work
glslangValidator -S comp -V a740-offset-wrap-comp.glsl -o /tmp/a740-offset-wrap-comp.spv
{
    echo "/* Generated: glslangValidator -V a740-offset-wrap-comp.glsl (do not edit). */"
    echo "static const uint32_t a740_offset_wrap_comp_spv[] = {"
    od -A n -t u4 -v /tmp/a740-offset-wrap-comp.spv | tr -s ' \t' ' ' | sed 's/^ //; s/ $//; s/ /, /g; s/$/,/' | sed '$ s/,$//'
    echo "};"
} > /work/a740-offset-wrap-comp-spv.h
head -3 /work/a740-offset-wrap-comp-spv.h
wc -l /work/a740-offset-wrap-comp-spv.h
