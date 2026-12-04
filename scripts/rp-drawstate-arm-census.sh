#!/bin/bash
# Command-stream accounting of one renderpass vehicle under several driver steers.
#
#   ICD=$PWD/out/drawstate-0062/freedreno_icd.hostout.json \
#   ARMS="off;price:TU_DEBUG=price_draw_state;hoist:TU_DEBUG=hoist_draw_state" \
#   scripts/rp-drawstate-arm-census.sh
#
# Unlike scripts/rp-cs-census.sh, which compares builds and shapes, this compares
# *arms of one library*: every arm runs the same binary and the same probe
# settings, and only the environment differs, so the dword counts are directly
# comparable. It answers "how many dwords of command stream and of state objects
# does the driver put into a frame under this steer", which is what the
# per-tile draw-state experiments (TU_DEBUG_price_draw_state,
# TU_DEBUG_hoist_draw_state) need: the GPU-time effect of a per-tile reload can
# only be read off a measurement whose CS delta is known.
#
# The numbers are packet accounting, not performance (docs/a-packet-count-evidence.md
# is the packet-evidence document; a decoded frame is structure, not a result).
#
# Requires cffdump (ninja src/freedreno/decode/cffdump) and the mesa source of that
# build for the register database, found by the same <tree>-build convention as
# scripts/rp-cs-census.sh, SRC_DIR overrides.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
icd="${ICD:?set ICD to the freedreno_icd.hostout.json of the build under test}"
bin="${RP_BIN:-/var/home/armada/opencode/build/a740-rp-bench}"
mesa="${MESA_BUILD:-/tmp/opencode/mesa27-msaa-store-build}"
image="${BUILD_IMAGE:-localhost/mesa-build-fedora44-wsi-glslang-vulkan}"
arms="${ARMS:-off;price:TU_DEBUG=price_draw_state;hoist:TU_DEBUG=hoist_draw_state}"
tag="${CELL_TAG:-drawstate}"
outdir="${OUTDIR:-$repo/results/raw/rp-bench/cs-census/$tag}"
work="${WORK:-/tmp/opencode/drawstate-census}"

build_rel="${mesa##*/}"
tree="${mesa%/*}"
[[ -x "$tree/$build_rel/src/freedreno/decode/cffdump" ]] || {
    echo "cffdump missing: $tree/$build_rel/src/freedreno/decode/cffdump" >&2; exit 1; }
src="${SRC_DIR:-}"
if [[ -z "$src" ]]; then
    for root in /var/home/armada/opencode /tmp/opencode; do
        cand="$root/${build_rel%-build}"
        [[ -f "$cand/src/freedreno/registers/adreno.xml" ]] && { src="$cand"; break; }
    done
fi
[[ -f "$src/src/freedreno/registers/adreno.xml" ]] || {
    echo "register database not found: set SRC_DIR to the mesa source of $mesa" >&2; exit 1; }

mkdir -p "$outdir" "$work"

# Arms are separated by ';' because an arm may carry several environment
# assignments: "name:VAR=1 VAR=2". An arm without ':' runs unsteered. The split
# must not go through word splitting, or an arm with a space becomes two arms.
IFS=';' read -ra arm_list <<< "$arms"
for arm in "${arm_list[@]}"; do
    name="${arm%%:*}"
    steer="${arm#*:}"
    [[ "$steer" == "$arm" ]] && steer=""
    cell="$tag-$name"
    rm -rf "$work/$cell"; mkdir -p "$work/$cell"
    read -ra steers <<< "$steer"
    env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
        VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
        FD_RD_DUMP=enable FD_RD_DUMP_PATH="$work/$cell" \
        "${steers[@]}" "$bin" > "$work/$cell.stdout" 2>&1
    last=$(ls "$work/$cell"/*.rd | sort | tail -1)
    podman run --rm -v "$work/$cell":/rd:z -v "$tree":/mesa:z -v "$src":/src:z "$image" \
        bash -c "RNN_PATH=/src/src/freedreno/registers:/src/src/freedreno/registers/adreno \
            /mesa/$build_rel/src/freedreno/decode/cffdump /rd/$(basename "$last")" \
        > "$outdir/$name.txt" 2>&1
    echo "$name: steer=[${steer:-none}] $(basename "$last") -> $outdir/$name.txt"
done

python3 - "$outdir" <<'PY'
import os, re, sys, collections
outdir = sys.argv[1]

def frame_accounting(path):
    """Dwords of the decoded (IB-expanded) frame, split by render region, plus the
    dwords of state objects CP_SET_DRAW_STATE asks the CP to fetch."""
    total = 0
    sds_dw = 0
    sds_groups = 0
    state_dw = 0
    tiles = 0
    mode = None
    per_region = collections.Counter()
    per_region_state = collections.Counter()
    state = {"op": None, "decs": [], "dwords": 0}

    def flush():
        nonlocal total, sds_dw, sds_groups, state_dw, tiles, mode
        op = state["op"]
        if op is None:
            return
        total += state["dwords"]
        if op == "CP_SET_MARKER":
            m = re.search(r"MODE = (RM[0-9A-Z_]+)", " ".join(state["decs"]))
            if m:
                mode = m.group(1)
                if mode == "RM6_BIN_RENDER_START":
                    tiles += 1
        elif op == "CP_SET_DRAW_STATE":
            blob = " ".join(state["decs"])
            if "DISABLE_ALL_GROUPS" not in blob:
                groups = len(re.findall(r"GROUP_ID", blob))
                fetched = sum(int(c) for c in re.findall(r"COUNT = (\d+)", blob))
                sds_dw += state["dwords"]
                sds_groups += groups
                state_dw += fetched
                per_region[mode or "(none)"] += state["dwords"]
                per_region_state[mode or "(none)"] += fetched

    for line in open(path, errors="replace"):
        m = re.search(r"opcode: (CP_[A-Z0-9_]+) \([0-9a-f]+\) \((\d+) dwords\)", line)
        if m:
            flush()
            state = {"op": m.group(1), "decs": [], "dwords": int(m.group(2))}
            continue
        if state["op"] and line.lstrip().startswith("{"):
            state["decs"].append(line.strip())
    flush()
    return total, sds_dw, sds_groups, state_dw, tiles, per_region, per_region_state

print()
print("decoded steady-state frame, one submit, IBs expanded")
print(f"{'arm':<10} {'dwords':>8} {'SET_DRAW_STATE':>14} {'share':>7} {'groups':>7} {'state KiB':>10} {'tiles':>6}")
rows = {}
for name in sorted(os.listdir(outdir)):
    if not name.endswith(".txt"):
        continue
    arm = name[:-4]
    total, sds, groups, state, tiles, per_region, per_region_state = frame_accounting(
        os.path.join(outdir, name))
    rows[arm] = (total, sds, state, per_region)
    print(f"{arm:<10} {total:>8} {sds:>14} {100.0*sds/total:>6.1f}% {groups:>7} "
          f"{state*4/1024:>10.1f} {tiles:>6}")

base = rows.get("off")
if base and len(rows) > 1:
    print()
    print("delta against the off arm")
    for arm, (total, sds, state, _) in sorted(rows.items()):
        if arm == "off":
            continue
        print(f"  {arm:<10} frame {total-base[0]:+6d} dwords   draw-state {sds-base[1]:+6d} dwords"
              f"   state fetched {(state-base[2])*4/1024:+.1f} KiB")
    print()
    print("draw-state dwords by render region (RM6_BIN_RENDER_START = inside the tiles):")
    for arm, (_, _, _, per_region) in sorted(rows.items()):
        regions = "  ".join(f"{k}={v}" for k, v in per_region.most_common(3))
        print(f"  {arm:<10} {regions}")
PY
