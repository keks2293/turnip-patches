#!/usr/bin/env bash
# How many AMBLE registrations a submit carries, as a function of the command buffers in it.
#
# results/rp-many-cb-prologue.log prices the per-command-buffer prologue at 7.03 us of GPU per
# empty command buffer, of which 1.99 us is the block of four CP_SET_AMBLE setups and their two
# CP_THREAD_CONTROL thread switches.  That is a GPU-time number.  This is the packet side of the
# same claim, which is what decides whether a hoist is the change it claims to be: the dump says
# how many registrations a submit carries and where they sit, and nothing in a timing run can
# show that.
#
# Expected, for the 0065 shape (two BIN_PREAMBLE registrations recorded once per submit, the
# PREAMBLE/POSTAMBLE pair left per command buffer):
#
#   per arm              CP_SET_AMBLE        CP_THREAD_CONTROL
#   amble_per_cb (old)   4N                  5N
#   hoisted (new)        2N + 2               4N + 3
#
# N is MCB_COUNT with MCB_SUBMITS=1, so one submit carries all N buffers.
#
# RD dumps are structure, not speed (docs/a740-packet-count-evidence.md); cffdump is built from
# the same tree as the driver with -Dtools=freedreno (scripts/build-candidate.sh).
#
# Usage:
#   ICD=../out/amble0065/freedreno_icd.hostout.json \
#   MESA_BUILD=/tmp/opencode/mesa27-amble0065-build/build scripts/mcb-amble-census.sh
#
# Env:
#   ICD         the driver to dump (required)
#   MCB_BIN     the bench (default $WORK_DIR/../out/bench/a740-many-cb-bench)
#   MESA_BUILD  build directory holding src/freedreno/decode/cffdump (required)
#   SRC_DIR     the matching source tree, for the register database (default: the worktree
#               beside <tree>-build, per the naming convention)
#   BUILD_IMAGE image to run cffdump in; use the image the tools were built in
#   COUNTS      the N values (default "4 16")
#   ARMS        TU_DEBUG values, "" for the default (default "amble_per_cb ")
#   OUTDIR      where the decoded streams go (default results/raw/mcb-census/amble)
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
icd="${ICD:?ICD=<path to freedreno_icd.hostout.json>}"
bin="${MCB_BIN:-$repo/../out/bench/a740-many-cb-bench}"
mesa="${MESA_BUILD:?MESA_BUILD=<build dir with cffdump>}"
image="${BUILD_IMAGE:-localhost/mesa-build-fedora44-wsi-glslang}"
counts="${COUNTS:-4 16}"
arms="${ARMS:-amble_per_cb }"
outdir="${OUTDIR:-$repo/results/raw/mcb-census/amble}"
work="${RUN_WORK:-/tmp/opencode/mcb-amble-census}"

[[ -f "$icd" ]] || { echo "ICD missing: $icd" >&2; exit 1; }
[[ -x "$bin" ]] || { echo "bench missing: $bin (scripts/build-test.sh)" >&2; exit 1; }
build_rel="${mesa##*/}"
tree="${mesa%/*}"
cffdump="$tree/$build_rel/src/freedreno/decode/cffdump"
[[ -x "$cffdump" ]] || { echo "cffdump missing: $cffdump (-Dtools=freedreno)" >&2; exit 1; }

src="${SRC_DIR:-}"
if [[ -z "$src" ]]; then
   for root in /var/home/armada/opencode /tmp/opencode; do
      cand="$root/${build_rel%-build}"
      [[ -f "$cand/src/freedreno/registers/adreno.xml" ]] && { src="$cand"; break; }
   done
fi
[[ -f "$src/src/freedreno/registers/adreno.xml" ]] || {
   echo "register database not found: set SRC_DIR to the source of $mesa" >&2; exit 1; }

mkdir -p "$outdir" "$work"

# $arms has to be able to carry the empty arm (TU_DEBUG unset = the default behaviour), which
# plain word-splitting drops, so build the list explicitly and append the empty one when the
# value ends in a space.
mapfile -t arm_list < <(printf '%s\n' $arms)
if [[ "${arms}" == *" " ]]; then arm_list+=(""); fi

for n in $counts; do
   for arm in "${arm_list[@]}"; do
      cell="n${n}-${arm:-default}"
      rm -rf "$work/$cell"; mkdir -p "$work/$cell"
      env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES \
          VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
          FD_RD_DUMP=enable FD_RD_DUMP_PATH="$work/$cell" \
          TU_DEBUG="$arm" MCB_COUNT="$n" MCB_SUBMITS=1 MCB_EMPTY="${MCB_EMPTY:-1}" \
          MCB_ITERS="${MCB_ITERS:-10}" MCB_WARMUP="${MCB_WARMUP:-2}" \
          "$bin" > "$work/$cell.stdout" 2>&1
      # The bench's cycle is three submits: the one carrying the timestamp start, the group
      # submit(s), and the one carrying the end.  With MCB_SUBMITS=1 the N command buffers are
      # in the middle one, i.e. second from the end of the directory - not the last file, which
      # is the end bracket alone (and decodes as one command buffer).
      mapfile -t rds < <(ls "$work/$cell"/*.rd | sort)
      last="${rds[${#rds[@]} + ${RD_PICK:--2}]}"
      echo "$cell: ${#rds[@]} submits, decoding $(basename "$last")"
      podman run --rm -v "$work/$cell":/rd:z -v "$tree":/mesa:z -v "$src":/src:z "$image" \
          bash -c "RNN_PATH=/src/src/freedreno/registers:/src/src/freedreno/registers/adreno \
              /mesa/$build_rel/src/freedreno/decode/cffdump /rd/$(basename "$last")" \
          > "$outdir/$cell.txt" 2>&1
   done
done

python3 - "$outdir" "$counts" "${arm_list[@]}" <<'PY'
import os, re, sys
outdir, counts, arms = sys.argv[1], sys.argv[2].split(), sys.argv[3:]
PACKET = re.compile(r"^\s*opcode: (CP_[A-Z0-9_]+)(?: \(\d+\))?(?: \((\d+) dwords\))?")
print("%-22s %8s %8s %10s %8s %12s %12s" %
      ("cell", "AMBLE", "THREAD", "dwords", "cmdstr", "AMBLE per CB", "THREAD per CB"))
for n in counts:
    for arm in arms:
        cell = "n%s-%s" % (n, arm or "default")
        path = os.path.join(outdir, cell + ".txt")
        if not os.path.exists(path):
            print("%-22s  (missing)" % cell); continue
        amb = thr = dw = cbs = 0
        for line in open(path, errors="replace"):
            if line.startswith("cmdstream"):
                cbs += 1
            m = PACKET.match(line)
            if not m: continue
            if m.group(1) == "CP_SET_AMBLE": amb += 1
            if m.group(1) == "CP_THREAD_CONTROL": thr += 1
            dw += int(m.group(2) or 0)
        per = lambda x: ("%.2f" % (x / cbs)) if cbs else "-"
        print("%-22s %8d %8d %10d %8d %12s %12s" %
              (cell, amb, thr, dw, cbs, per(amb), per(thr)))
PY
echo "DONE -> $outdir"
