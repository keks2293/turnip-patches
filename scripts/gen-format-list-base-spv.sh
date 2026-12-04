#!/bin/bash
# Generate a740-format-list-base-spv.h from a740-format-list-base.comp (run in
# the glslang container), same convention as gen-nv12-spv.sh.
#
#   podman run --rm -v /var/home/armada/opencode/turnip-patches:/repo:z \
#       -w /repo/tests localhost/mesa-build-fedora44-wsi-glslang-vulkan \
#       bash /repo/scripts/gen-format-list-base-spv.sh
set -euxo pipefail
cd "$(dirname "$0")/../tests"

src=a740-format-list-base
glslangValidator -S comp --target-env vulkan1.1 "$src.comp" -o "/tmp/$src.spv"
{
    echo "/* Generated: glslangValidator -S comp --target-env vulkan1.1 $src.comp (do not edit). */"
    echo "static const uint32_t a740_format_list_base_spv[] = {"
    od -A n -t u4 -v "/tmp/$src.spv" | tr -s ' \t' ' ' | sed 's/^ //; s/ $//; s/ /, /g; s/$/,/' | sed '$ s/,$//'
    echo "};"
} > "${src}-spv.h"
head -2 "${src}-spv.h"
wc -c "${src}-spv.h"
