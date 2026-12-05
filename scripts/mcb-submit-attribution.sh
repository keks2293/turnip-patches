#!/usr/bin/env bash
# Attribute the per-submit boundary cost of a many-command-buffer client.
#
# results/rp-many-cb-prologue.log sec. 8 measured the number and could not say who
# charges it: 64 command buffers cost 634 583 ns of GPU time in one submit and
# 930 312 ns in 64 submits, i.e. +4 621 ns of GPU per buffer for the submit boundary,
# against 5.88 us of CPU per submit ioctl.  The log leaves it open whether that is
# driver-emitted work (a re-invalidate at submit, which would be ours to fix) or the
# kernel's per-IB submission and CP pipeline drain (which would not be), and says the
# submit trace is needed.  It is not: the two hypotheses differ in content dependence,
# and the bench can hold everything else fixed.
#
#   tests/a740-many-cb-bench.c  MCB_EMPTY=1 records the N buffers empty (begin/end
#   only), MCB_SUBMITS=1 puts them in one submit and MCB_SUBMITS=N in one each.
#
# So the design is the 2x2:
#
#   extra_per_submit(content) = (gpu_NS(content, N submits) - gpu_NS(content, 1 submit)) / N
#
#   - empty buffers     -> no render pass, no attachment, no mode decision
#   - buffers with a pass -> a clear-and-store render pass in every buffer
#
# If extra_per_submit is the same in both rows, the cost does not depend on what the
# driver was asked to record, and therefore is not driver-emitted per-buffer content:
# it is the boundary itself (IB fetch, pipeline drain and refill, the kernel's submit
# path).  If it is larger with content, the difference is the driver's own per-submit
# work and is worth a patch.  A third pair repeats the empty row at N=16 to show the
# per-submit cost is a constant rather than an artifact of N=64.
#
# All arms run on one library, so the only differences are environment.  Each pair is
# an ABBA run through scripts/run-ab-bench.sh, which applies the clock rule and prints
# the same-arm spread; the spread is the floor of the delta.
#
# Usage:
#   ICD=../out/p65/freedreno_icd.hostout.json scripts/mcb-submit-attribution.sh
#   ROUNDS=7 TOP_MHZ=680 scripts/mcb-submit-attribution.sh
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
icd="${ICD:-$repo/../out/p65/freedreno_icd.hostout.json}"
bench="${BENCH:-$repo/../out/bench/a740-many-cb-bench}"
rounds="${ROUNDS:-5}"
iters="${MCB_ITERS:-200}"
warmup="${MCB_WARMUP:-40}"
top="${TOP_MHZ:-680}"

for f in "$icd" "$bench"; do
   [ -e "$f" ] || { echo "missing $f" >&2; exit 1; }
done

pair() { # pair <outdir-tag> <count> <empty>
   local tag="$1" count="$2" empty="$3"
   local shape="MCB_COUNT=$count MCB_ITERS=$iters MCB_WARMUP=$warmup MCB_EMPTY=$empty TU_DEBUG=none"
   echo "### $tag: MCB_COUNT=$count MCB_EMPTY=$empty, one submit vs $count submits"
   BENCH="$bench" BASE_ICD="$icd" CAND_ICD="$icd" ROUNDS="$rounds" TOP_MHZ="$top" \
   OUTDIR="$repo/results/raw/bench/mcbattr-$tag" \
   BASE_ENV="MCB_SUBMITS=1 $shape" CAND_ENV="MCB_SUBMITS=$count $shape" \
   "$repo/scripts/run-ab-bench.sh"
}

pair empty64  64 1
pair work64   64 0
pair empty16  16 1
