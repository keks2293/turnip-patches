#!/bin/bash
# Generate results/fmt-list-base-gate-table.log: the host-side enumeration of
# the UBWC format-list gate, before and after patch 0064, under the a7xx_gen2
# and a7xx_gen3 property sets.  It is a host build, not a device run - A740 is
# gen2, so the gen3 half of the question cannot be asked on the hardware (see
# the header of the source file).
#
#   scripts/gen-format-list-gate-table.sh [mesa-tree] [mesa-build-dir]
#
# <mesa-tree> must be the tree the patch is applied to (the gate's new body is
# copied from it); <mesa-build-dir> is any configured Mesa build directory, used
# only for the generated u_format_gen.h.  The image carries the compiler.
set -euo pipefail

tree="${1:-/var/home/armada/opencode/mesa27-p64}"
build="${2:-/tmp/opencode/mesa-p65-build-a/build}"
tests="$(cd "$(dirname "$0")/../tests" && pwd)"
out="$(cd "$(dirname "$0")/.." && pwd)/results/fmt-list-base-gate-table.log"

[[ -f "$tests/host-format-list-gate-table.c" ]] || { echo "no $tests/host-format-list-gate-table.c" >&2; exit 1; }
[[ -f "$build/util/format/u_format_gen.h" || -d "$build" ]] || { echo "no build dir at $build" >&2; exit 1; }

if [[ ! -f "$out" ]]; then
    echo "$out does not exist; the script writes only the run output, the header" \
         "explaining what the numbers mean is committed with the file." >&2
fi

podman run --rm \
    -v "$tree":/src:Z \
    -v "$tests":/work:z \
    -v "$build":/build:z \
    localhost/mesa-build-fedora44-wsi-glslang-vulkan \
    bash -c 'cd /src && gcc -O1 -Wall -DHAVE_ENDIAN_H=1 -I. -Iinclude -Isrc \
        -Isrc/gallium/include -Isrc/freedreno/common -I/build -I/build/src \
        -o /work/host-format-list-gate-table /work/host-format-list-gate-table.c \
        && /work/host-format-list-gate-table'
