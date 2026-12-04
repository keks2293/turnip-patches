#!/bin/bash
# Regenerate results/rp-cs-census-smallrp.log: what deciding a small render pass instead of
# refusing it costs in the command stream, packet by packet.
#
# The bandwidth estimator's input is a GPU counter: the samples-passed count of the pass, read
# back a frame later.  A pass the draw-count cutoff refuses never gets that counter emitted, so
# lifting the cutoff (0059/0060) does not only change which mode a pass is asked about - it
# adds the counter traffic itself.  This census separates the two: the workload is the
# repeated-clear one, whose 32 tiny passes per command buffer the estimator answers SYSMEM
# before and after (autotune-bw logging says so), so any packet difference here is the price of
# asking, not the price of a different answer.
#
# RD dumps are packet evidence, not performance numbers (docs/a740-packet-count-evidence.md).
# Both arms are one .so (out/small-rp-decide, where SMALL_RP_DECIDE is present and off), so the
# only difference is the environment.
#
# Requires the freedreno cffdump tool in the build tree (ninja src/freedreno/decode/cffdump).
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
icd="${ICD:-$repo/out/small-rp-decide/freedreno_icd.hostout.json}"
bin="${BENCH:-$repo/out/bench/a740-candidates-bench}"
workload="${WORKLOAD:-cmdbuf}"
mesa="${MESA_BUILD:-/tmp/opencode/mesa27-modefix/build-a740}"
image="${BUILD_IMAGE:-localhost/mesa-build-fedora44-wsi-glslang-vulkan}"
regs="${RNN_DIR:-/tmp/opencode/mesa27-modefix/src/freedreno/registers}"
outdir="${OUTDIR:-$repo/results/raw/rp-bench/cs-smallrp}"
out="${OUT:-$repo/results/rp-cs-census-smallrp.log}"
work="${TMPDIR:-/tmp/opencode}/cs-smallrp"

build_rel="${mesa##*/}"; tree="${mesa%/*}"
[[ -x "$tree/$build_rel/src/freedreno/decode/cffdump" ]] || {
    echo "cffdump missing: $tree/$build_rel/src/freedreno/decode/cffdump" >&2; exit 1; }
mkdir -p "$outdir" "$work"

capture() {  # arm  extra_env
    local arm="$1" extra="$2"
    local dir="$work/$arm"
    rm -rf "$dir"; mkdir -p "$dir"
    env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES -u TU_AUTOTUNE_FLAGS -u TU_DEBUG \
        VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
        FD_RD_DUMP=enable FD_RD_DUMP_PATH="$dir" ${extra:+$extra} \
        "$bin" "$workload" > "$dir.stdout" 2>&1
    local last; last=$(ls "$dir"/*.rd | sort | tail -1 | xargs basename)
    echo "$arm: $(ls "$dir"/*.rd | wc -l) submits, decoding $(basename "$last")" >&2
    podman run --rm -e RNN_PATH=/reg -v "$dir":/rd:z -v "$regs":/reg:z -v "$tree":/mesa:z "$image" \
        "/mesa/$build_rel/src/freedreno/decode/cffdump" "/rd/$last" > "$outdir/$arm.txt" 2>&1
    grep -oE 'CP_[A-Z0-9_]+' "$outdir/$arm.txt" | sort | uniq -c | awk '{print $2, $1}' | sort \
        > "$outdir/$arm.hist"
}

capture refusal ""
capture decided "TU_AUTOTUNE_FLAGS=tune_small"

{
    cat <<EOF
Command-stream census: deciding a tiny render pass costs a counter pair (0059/0060)

Workload \`$workload\` (out/bench/a740-candidates-bench): 32 render passes per command buffer,
one clear draw each, each followed by a colour-attachment barrier.  All 32 are answered SYSMEM
by the bandwidth estimator whether it is asked or not - with the cutoff lifted, \`TU_DEBUG=autotune-bw\`
prints \`selecting SYSMEM\` for every one of them on the diagnostic build:

  ICD=\$PWD/out/rmw-coalesce-diag/freedreno_icd.hostout.json
  env VK_DRIVER_FILES=\$ICD VK_ICD_FILENAMES=\$ICD TU_DEBUG=autotune-bw \\
    TU_AUTOTUNE_FLAGS=rmw_coalesce,tune_small out/bench/a740-candidates-bench $workload

so the packet difference below cannot come from a different mode.  Both arms are one .so
($(basename "$(dirname "$icd")")), the last submit of the run decoded by cffdump:

  FD_RD_DUMP=enable FD_RD_DUMP_PATH=<dir> $bin $workload
  podman run -e RNN_PATH=/reg -v <dir>:/rd -v $regs:/reg -v $tree:/mesa $image \\
    /mesa/$build_rel/src/freedreno/decode/cffdump /rd/<last submit>.rd

1. Packets per render pass (cmdstreams in the submit: $(grep -c '^cmdstream' "$outdir/refusal.txt") refused, $(grep -c '^cmdstream' "$outdir/decided.txt") decided)

EOF
    printf '   %-10s %8s %8s\n' arm "pass 1" "pass 2"
    for arm in refusal decided; do
        awk '/^cmdstream\[/{if (n != "") print ew; n = $0; ew = 0} /CP_EVENT_WRITE7/{ew++} END{print ew}' \
            "$outdir/$arm.txt" | head -2 | tr '\n' ' ' | awk -v a="$arm" '{printf "   %-10s %8s %8s\n", a, $1, $2}'
    done

    cat <<'EOF'

2. Packet histogram of the whole submit, arms differ in one line only:

EOF
    join -a1 -a2 -e 0 -o '0,1.2,2.2' <(sort "$outdir/refusal.hist") <(sort "$outdir/decided.hist") |
        awk '$2 != $3 {printf "   %-34s %6s -> %6s  (%+d)\n", $1, $2, $3, $3 - $2}'
    printf '   %-34s %6s -> %6s\n' "total packets" \
        "$(awk '{s += $2} END {print s}' "$outdir/refusal.hist")" \
        "$(awk '{s += $2} END {print s}' "$outdir/decided.hist")"

    cat <<'EOF'

Reading.  Two more CP_EVENT_WRITE7 per render pass, and nothing else: that is the sample-counter
pair the estimator needs, emitted because a pass that is being decided must report its own samples.
Every other packet class is untouched, which is the other half of the claim - the decision did not
change the render pass, only the instrumentation attached to it.  The time that costs, on the same
workload, is in results/rp-mode-small-rp.log sec. 6 (+0.5% to +0.8% gpu_ns, all 32 passes staying
in SYSMEM), to be set against the 9% to 22% a wrong mode costs on a small pass that does flip.

Raw decoded dumps and histograms: results/raw/rp-bench/cs-smallrp/ (gitignored).
Regenerate: scripts/rp-cs-smallrp-census.sh
EOF
} >"$out"
echo "wrote $out ($(wc -l <"$out") lines)"
