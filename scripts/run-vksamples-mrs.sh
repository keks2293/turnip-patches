#!/usr/bin/env bash
# Run the Vulkan-Samples matrix for base + MR arms, strictly one GPU load at a time.
#
# Usage: scripts/run-vksamples-mrs.sh [arm ...]     (default: 47703 47704 47705 47707 47708)
#   BASE_ONLY=1 scripts/run-vksamples-mrs.sh        # baseline only
#
# Expects ICD manifests at $ICD_ROOT/mr-base/freedreno_icd.hostout.json and
# $ICD_ROOT/mr<NNNNN>/freedreno_icd.hostout.json.
set -u

repo="$(cd "$(dirname "$0")/.." && pwd)"
icd_root="${ICD_ROOT:-/var/home/armada/opencode/out}"
out="${OUTDIR:-$repo/results/vksamples}"
mrs=("$@")
if [ ${#mrs[@]} -eq 0 ]; then
	mrs=(47703 47704 47705 47707 47708)
fi

if [ "${BASE_ONLY:-0}" = 1 ]; then
	"$repo/scripts/run-vksamples-arm.sh" base "$icd_root/mr-base/freedreno_icd.hostout.json"
	exit $?
fi

run_arm() {
	local arm=$1 dir=base
	[ "$arm" = base ] || dir="mr$arm"
	"$repo/scripts/run-vksamples-arm.sh" "$arm" "$icd_root/$dir/freedreno_icd.hostout.json"
}

if [ "${SKIP_BASE:-0}" != 1 ] && [ ! -s "$out/summary-base.tsv" ]; then
	run_arm base
fi
for mr in "${mrs[@]}"; do
	run_arm "$mr"
done
