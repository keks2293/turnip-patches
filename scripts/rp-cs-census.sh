#!/bin/bash
# Command-stream census of the renderpass vehicle: what a frame actually contains.
#
# RD dumps are packet evidence, not performance numbers (docs/a740-packet-count-evidence.md).
# The point of this census is structure: how the draw calls, tile markers, cache events and
# waits are arranged inside a submitted frame, and which part of that grows with the number
# of tiles.  The 0027 wfi_census diagnostic says how many waits the driver asked for; this
# says what the command processor is told to do with them and in whose company.
#
# Requires a build of the freedreno cffdump tool (ninja src/freedreno/decode/cffdump) in
# MESA_BUILD, and the podman image used to build it.  Dumps are taken with the driver's own
# RD dumper: FD_RD_DUMP=enable FD_RD_DUMP_PATH=<dir>.
#
# Usage:
#   MESA_BUILD=/tmp/opencode/mesa27-modefix/build-a740 scripts/rp-cs-census.sh
#   SHAPES="2" MODES="prefer_gmem" ICD=out/mode-replay-k2m/freedreno_icd.hostout.json \
#       scripts/rp-cs-census.sh
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
icd="${ICD:-$repo/out/mode-replay-k2m/freedreno_icd.hostout.json}"
bin="${RP_BIN:-/var/home/armada/opencode/build/a740-rp-bench}"
mesa="${MESA_BUILD:-/tmp/opencode/mesa27-modefix/build-a740}"
image="${BUILD_IMAGE:-localhost/mesa-build-fedora44-wsi-glslang-vulkan}"
shapes="${SHAPES:-0 2 3}"
modes="${MODES:-prefer_gmem prefer_sysmem}"
outdir="${OUTDIR:-$repo/results/raw/rp-bench/cs-census}"
work="${WORK:-/tmp/opencode/cs-census}"

[[ -f "$icd" ]] || { echo "ICD missing: $icd" >&2; exit 1; }
# cffdump lives in the build tree; the container sees the tree root at /mesa, which is also
# what the build's relative paths were configured with.
build_rel="${mesa##*/}"
tree="${mesa%/*}"
[[ -x "$tree/$build_rel/src/freedreno/decode/cffdump" ]] || {
    echo "cffdump missing: $tree/$build_rel/src/freedreno/decode/cffdump - ninja src/freedreno/decode/cffdump" >&2
    exit 1; }
mkdir -p "$outdir" "$work"

for shape in $shapes; do
    for mode in $modes; do
        # CELL_TAG keeps several builds apart in one directory (base, p52, ...), so the
        # report can show them as columns of the same shape.
        cell="${CELL_TAG:+${CELL_TAG}-}s${shape}-${mode}"
        rm -rf "$work/$cell"
        mkdir -p "$work/$cell"
        env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
            VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
            FD_RD_DUMP=enable FD_RD_DUMP_PATH="$work/$cell" \
            TU_AUTOTUNE_ALGO="$mode" RP_SHAPE="$shape" RP_CYCLES="${RP_CYCLES:-2}" \
            "$bin" > "$work/$cell.stdout" 2>&1
        # The probe submits once per cycle, plus setup submissions before the first frame;
        # two cycles and the last dump is a steady-state frame.
        last=$(ls "$work/$cell"/*.rd | sort | tail -1)
        echo "$cell: $(ls "$work/$cell"/*.rd | wc -l) submits, decoding $(basename "$last")"
        # cffdump resolves the register database through RNN_PATH, and the database lives in
        # the source tree (registers/adreno.xml includes registers/adreno/*.xml); the build dir
        # only gets adreno.xml.h. Without this it dies with "couldn't find database file" and,
        # under set -e, the census stops after its first cell. The source tree is not recorded
        # anywhere on the host side (build.ninja stores the path meson saw inside the
        # container), so find it by this repository's naming convention: <tree>-build beside
        # <tree>, and SRC_DIR overrides.
        src="${SRC_DIR:-}"
        if [[ -z "$src" ]]; then
            for root in /var/home/armada/opencode /tmp/opencode; do
                cand="$root/${build_rel%-build}"
                [[ -f "$cand/src/freedreno/registers/adreno.xml" ]] && { src="$cand"; break; }
            done
        fi
        [[ -f "$src/src/freedreno/registers/adreno.xml" ]] || {
            echo "register database not found: set SRC_DIR to the mesa source of $mesa" >&2
            exit 1; }
        podman run --rm -v "$work/$cell":/rd:z -v "$tree":/mesa:z -v "$src":/src:z "$image" \
            bash -c "RNN_PATH=/src/src/freedreno/registers:/src/src/freedreno/registers/adreno \
                /mesa/$build_rel/src/freedreno/decode/cffdump /rd/$(basename "$last")" \
            > "$outdir/$cell.txt" 2>&1
        echo "   $(wc -l < "$outdir/$cell.txt") decoded lines, $(grep -c '^cmdstream' "$outdir/$cell.txt") cmdstreams"
    done
done
echo "DONE cs census -> $outdir"
