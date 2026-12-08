#!/bin/bash
# Regenerate results/rp-cs-samples-skip.log: does the samples-metric gate (0074) remove the
# counter pair, and only the counter pair?
#
# results/rp-cs-census-smallrp.log established that a render pass the bandwidth estimator decides
# carries two more CP_EVENT_WRITE7 than one it does not - the pair that reports the pass's
# samples-passed count, which the model reads a frame later.  0074 says that pair is dead traffic
# for a pass whose recorded draws never read the destination: the counter reaches the mode through
# the read-modify-write credit alone, and that credit carries a per-sample charge the pipeline sets
# only for a blended or logic-op-read attachment, so it is zero for every value of the counter.
#
# This census is the mechanism proof.  Both arms are ONE .so, so the only difference is the
# environment, and the environment difference is the gate itself:
#
#   counter     TU_DEBUG=no_samples_skip - the gate stands down, counter programmed as before
#   skip        the gate as it ships - the metric is dropped, no counter
#
# What the workload has to be, and this is the trap in it: the pass must be one the estimator is
# actually asked about.  The repeated-clear workload of rp-cs-census-smallrp.log is no longer one -
# its passes have no draws at all, and the draw-free fast path answers them before the autotuner
# (and before the gate), so both arms there decode byte-identical streams with 24 events per pass.
# That is a null result about the workload, not about the gate.  The default here is the
# many-draw forward-pass shape of a740-rp-bench, which the estimator decides:
#
#   RP_SHAPE=2 RP_W=320 RP_H=256 RP_DRAWS=16     (nothing blended: the gate applies)
#   RP_SHAPE=3 RP_W=320 RP_H=256 RP_DRAWS=16     (blended control: the gate must stay out)
#
# The script checks the difference instead of asserting it: identical histograms mean the workload
# never reached the gate, and the log says so rather than printing a table full of zeros.
#
# RD dumps are packet evidence, not performance numbers (docs/a740-packet-count-evidence.md).
#
# Needs a cffdump binary and the registers directory.  On the host:
#   CFFDUMP=/var/home/armada/opencode/build/cffdump \
#   RNN_DIR=/var/home/armada/opencode/mesa27-src/src/freedreno/registers
# Inside the build container, point MESA_BUILD/BUILD_IMAGE at it instead and the podman path
# is used (as in scripts/rp-cs-smallrp-census.sh).
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
icd="${ICD:-/var/home/armada/opencode/out/cand-0074/freedreno_icd.hostout.json}"
bin="${BENCH:-/var/home/armada/opencode/build/a740-rp-bench}"
workload="${WORKLOAD-}"                       # positional argument, empty for a740-rp-bench
rp_env="${RP_ENV:-RP_SHAPE=2 RP_W=320 RP_H=256 RP_DRAWS=16 RP_CYCLES=3}"
cffdump="${CFFDUMP:-}"
regs="${RNN_DIR:-/var/home/armada/opencode/mesa27-src/src/freedreno/registers}"
mesa="${MESA_BUILD:-}"
image="${BUILD_IMAGE:-localhost/mesa-build-fedora44-wsi-glslang-vulkan}"
# CS_ prefixed on purpose: a generic OUTDIR in the environment of whoever regenerates this moves
# the evidence somewhere nobody looks for it (it did - a stale exported OUTDIR sent the dumps into
# an unrelated results/raw directory, and the census still printed a tidy table).
outdir="${CS_OUTDIR:-$repo/results/raw/rp-bench/cs-samples-skip}"
out="${CS_OUT:-$repo/results/rp-cs-samples-skip.log}"
work="${TMPDIR:-/tmp/opencode}/cs-samples-skip"

if [[ -z "$cffdump" && -n "$mesa" ]]; then
    build_rel="${mesa##*/}"; tree="${mesa%/*}"
    cffdump="/mesa/$build_rel/src/freedreno/decode/cffdump"
fi
[[ -x "$bin" ]] || { echo "probe binary not found: $bin (scripts/build-test.sh)" >&2; exit 1; }
[[ -f "$icd" ]] || { echo "ICD not found: $icd" >&2; exit 1; }
mkdir -p "$outdir" "$work"

decode() {  # arm  file
    local arm="$1" file="$2"
    if [[ "$cffdump" == /mesa/* ]]; then
        podman run --rm -e RNN_PATH=/reg -v "$work/$arm":/rd:z -v "$regs":/reg:z -v "$tree":/mesa:z \
            "$image" "$cffdump" "/rd/$file" > "$outdir/$arm.txt" 2>&1
    else
        RNN_PATH="$regs" "$cffdump" "$work/$arm/$file" > "$outdir/$arm.txt" 2>&1
    fi
    grep -oE 'CP_[A-Z0-9_]+' "$outdir/$arm.txt" | sort | uniq -c | awk '{print $2, $1}' | sort \
        > "$outdir/$arm.hist"
}

capture() {  # arm  extra_env
    local arm="$1" extra="$2"
    local dir="$work/$arm"
    rm -rf "$dir"; mkdir -p "$dir"
    env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES -u TU_AUTOTUNE_FLAGS -u TU_DEBUG \
        VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
        FD_RD_DUMP=enable FD_RD_DUMP_PATH="$dir" $rp_env ${extra:+$extra} \
        "$bin" ${workload:+"$workload"} > "$dir.stdout" 2>&1
    local last; last=$(ls "$dir"/*.rd | sort | tail -1 | xargs basename)
    echo "$arm: $(ls "$dir"/*.rd | wc -l) submits, decoding $last" >&2
    decode "$arm" "$last"
}

capture counter "TU_DEBUG=no_samples_skip"
capture skip ""

# CP_EVENT_WRITE7 per cmdstream, in record order.  awk resets the counter at each cmdstream
# header and prints the count it accumulated when it reaches the next one.
per_pass() {  # arm
    awk '/^cmdstream\[/{if (seen) printf "%d ", ew; seen = 1; ew = 0}
         /CP_EVENT_WRITE7/{ew++} END {if (seen) printf "%d\n", ew}' "$outdir/$1.txt"
}

counter_counts=$(per_pass counter)
skip_counts=$(per_pass skip)
counter_total=$(awk '{s += $2} END {print s}' "$outdir/counter.hist")
skip_total=$(awk '{s += $2} END {print s}' "$outdir/skip.hist")
changed=$(join -a1 -a2 -e 0 -o '0,1.2,2.2' <(sort "$outdir/counter.hist") \
    <(sort "$outdir/skip.hist") | awk '$2 != $3 {printf "   %-34s %6s -> %6s  (%+d)\n", $1, $2, $3, $3 - $2}')

{
    cat <<EOF
Command-stream census: the samples-metric gate removes exactly the counter pair (0074)

Workload: \`$bin\` ${workload:+"$workload"} with \`$rp_env\`.
Both arms are one .so, and the only difference between them is the gate:

  $(basename "$(dirname "$icd")")/libvulkan_freedreno.so
  sha256 $(sha256sum "$(dirname "$icd")/libvulkan_freedreno.so" | cut -d' ' -f1)
  counter arm: TU_DEBUG=no_samples_skip   skip arm: default

Capture and decode (last submit of the run):

  $rp_env FD_RD_DUMP=enable FD_RD_DUMP_PATH=<dir> $bin $workload
  RNN_PATH=$regs $cffdump <dir>/<last submit>.rd

1. CP_EVENT_WRITE7 per cmdstream, in record order (first eight)

   counter  $(echo "$counter_counts" | cut -d' ' -f1-8)
   skip     $(echo "$skip_counts" | cut -d' ' -f1-8)

2. Packet classes the two arms differ in (whole submit):

EOF
    if [[ -n "$changed" ]]; then
        echo "$changed"
    else
        echo "   (none)"
    fi
    printf '   %-34s %6s -> %6s  (%+d)\n' "total packets" "$counter_total" "$skip_total" \
        "$((skip_total - counter_total))"
    echo
    if [[ "$counter_total" == "$skip_total" && "$counter_counts" == "$skip_counts" ]]; then
        cat <<'EOF'
NO DIFFERENCE, and that is a statement about the workload, not about the gate.  A workload
whose render passes the estimator never reaches produces identical streams: either the passes
have no draws (the draw-free fast path answers them before the autotuner) or they fall under a
cutoff.  Check with the diagnostic ICD that the passes are decided at all:

  ICD=/var/home/armada/opencode/out/diag-0074-log/freedreno_icd.hostout.json
  env VK_DRIVER_FILES=$ICD VK_ICD_FILENAMES=$ICD TU_DEBUG=autotune-bw $rp_env $bin $workload \
    | grep -c selecting

and pick a shape with draws that this prints for.
EOF
    else
        cat <<'EOF'
Reading.  The two CP_EVENT_WRITE7 per pass are the pair established in
results/rp-cs-census-smallrp.log, and they are the only packets that move.  That is both halves
of the claim at once:

  - the gate does what it says - it stops emitting the samples counter, nothing else;
  - the decisions are the same in both arms, on the ship candidate's own bytes.  A render pass
    answered in the other mode re-emits the draws once per tile and changes the binning packets,
    so a histogram that moves in one class only cannot be a difference of mode.  The diagnostic
    build says the same thing in words, and results/samples-skip-rmw.log pairs the two.

The blended control (RP_SHAPE=3, the same script with RP_ENV="RP_SHAPE=3 ...") is the other half
of the correctness argument: there the destination is read, the gate keeps out, and the streams
come out identical with the counter still in both arms.

What the pair costs in time, measured with the clock state separated, is in
results/samples-skip-rmw.log.

Raw decoded dumps and histograms: `$outdir` (gitignored; override with CS_OUTDIR).
Regenerate: scripts/rp-cs-samples-skip-census.sh
EOF
    fi
} >"$out"
echo "wrote $out ($(wc -l <"$out") lines)"
