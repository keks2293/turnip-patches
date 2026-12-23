#!/usr/bin/env bash
# Run the four standalone hello_triangle samples in a real Wayland window.
#
# These samples call init_instance() by hand and do not support
# VK_EXT_headless_surface.  The build must include XCB *and* Wayland surface
# instance extensions; scripts/vksamples-wayland-standalone.patch adds the
# Wayland extension next to the XCB one in the four samples (test build only,
# no driver change).  Run on the framebuffer/Wayland session, not over ssh.
#
# Usage: scripts/run-vksamples-standalone.sh [arm ...]
set -u

repo="$(cd "$(dirname "$0")/.." && pwd)"
icd_root="${ICD_ROOT:-/var/home/armada/opencode/out}"
out="${OUTDIR:-$repo/results/vksamples}"
src="${VKS_SRC:-/var/home/armada/opencode/vulkan-samples}"
bin="${VKS_BIN:-/var/home/armada/opencode/out/vksamples/vulkan_samples}"
libs="${VKS_LIBS:-/var/home/armada/opencode/out/vksamples}"
mrs=("$@")
if [ ${#mrs[@]} -eq 0 ]; then
	mrs=(47703 47704 47705 47707 47708)
fi

cd "$src" || exit 1
unset VK_ICD_FILENAMES
export LD_LIBRARY_PATH="$libs"
summary="$out/summary-standalone.tsv"
: > "$summary"

for arm in base "${mrs[@]}"; do
	dir=base
	[ "$arm" = base ] || dir="mr$arm"
	export VK_DRIVER_FILES="$icd_root/$dir/freedreno_icd.hostout.json"
	for s in hello_triangle hello_triangle_1_3 hpp_hello_triangle hpp_hello_triangle_1_3; do
		log="$out/logs/$arm/$s-wayland.log"
		timeout -k 2 30 "$bin" sample "$s" --benchmark --stop-after-frame 40 --hideui \
			> "$log" 2>&1
		rc=$?
		bench=$(grep -a 'Benchmark for .* completed' "$log" | tail -1 | sed 's/^.*completed in //')
		printf '%s\t%s\t%s\t%s\n' "$arm" "$s" "$rc" "${bench:--}" >> "$summary"
		printf '%-5s %-24s rc=%s %s\n' "$arm" "$s" "$rc" "${bench:--}"
	done
done
