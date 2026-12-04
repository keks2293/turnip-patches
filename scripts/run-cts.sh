#!/usr/bin/env bash
# Run a targeted deqp-vk subset against one ICD, keeping raw logs under results/raw.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
cts_bin="${CTS_BIN:-/var/home/armada/opencode/cts/build/external/vulkancts/modules/vulkan/deqp-vk}"
icd="${ICD:-$repo/out/a740-opt-no0009/freedreno_icd.hostout.json}"
label="${LABEL:-candidate}"
outdir="${OUTDIR:-$repo/results/raw/cts-$label-$(date -u +%Y%m%dT%H%M%SZ)}"
casefile="${CASEFILE:-}"
cases="${CASES:-dEQP-VK.api.command_buffers.*,dEQP-VK.api.copy_and_blit.*,dEQP-VK.image.*,dEQP-VK.synchronization.*}"
if [[ -n "$casefile" ]]; then
    [[ -f "$casefile" ]] || { echo "Case file not found: $casefile" >&2; exit 1; }
    cases="$(paste -sd, "$casefile")"
fi

usage() {
    cat <<EOF
Usage: $0 [options]
  CTS_BIN=...   deqp-vk binary (default: $cts_bin)
  ICD=...       ICD json used through VK_DRIVER_FILES (default: $icd)
  LABEL=...     log label (default: $label)
  OUTDIR=...    raw log directory (default: $outdir)
  CASES=...     comma-separated deqp-case patterns (default: $cases)
  CASEFILE=...  file with one exact case per line (overrides CASES)
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
    usage
    exit 0
fi

[[ -x "$cts_bin" ]] || { echo "deqp-vk not found or not executable: $cts_bin" >&2; exit 1; }
[[ -f "$icd" ]] || { echo "ICD not found: $icd" >&2; exit 1; }

mkdir -p "$outdir"

# deqp-vk resolves shader resources relative to CWD.
cd "$(dirname "$cts_bin")"

export VK_DRIVER_FILES="$icd"
export VK_ICD_FILENAMES="$icd"

echo "CTS binary : $cts_bin"
echo "ICD        : $icd"
echo "Label      : $label"
echo "Cases      : $cases"
echo "Raw logs   : $outdir"

"$cts_bin" \
    --deqp-case="$cases" \
    --deqp-log-filename="$outdir/$label.qpa" \
    --deqp-runmode=execute \
    --deqp-surface-type=pbuffer \
    --deqp-visibility=hidden \
    --deqp-base-seed=0 \
    2>&1 | tee "$outdir/$label.stdout.log"

echo "Raw result: $outdir/$label.qpa"
