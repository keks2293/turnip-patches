#!/usr/bin/env bash
# Run the Khronos Vulkan-Samples suite headless against one ICD arm.
#
# Every sample gets its own TMPDIR: pipeline_cache/hpp_pipeline_cache write
# pipeline_cache.data / cache.data into std::filesystem::temp_directory_path(),
# and sharing that directory between arms makes a later arm read a cache written
# by a different driver build (seen as std::bad_alloc on 47705/47707/47708).
#
# Usage:
#   scripts/run-vksamples-arm.sh <arm> <freedreno_icd.hostout.json> [names-file]
#
# Env:
#   VKS_SRC   Vulkan-Samples checkout (default /var/home/armada/opencode/vulkan-samples)
#   VKS_BIN   vulkan_samples binary (default /var/home/armada/opencode/out/vksamples/vulkan_samples)
#   VKS_LIBS  dir with liboctomap.so/libdynamicEDT3d.so (default /var/home/armada/opencode/out/vksamples)
#   OUTDIR    results dir (default <repo>/results/vksamples)
#   NAMES     sample list, one per line (default <repo>/results/vksamples/names.txt)
#   FRAMES    benchmark frames (default 40)
#   TIMEOUT   per-sample timeout in seconds (default 45)
set -u

arm="${1:?arm name required}"
icd="${2:?ICD manifest required}"
repo="$(cd "$(dirname "$0")/.." && pwd)"
src="${VKS_SRC:-/var/home/armada/opencode/vulkan-samples}"
bin="${VKS_BIN:-/var/home/armada/opencode/out/vksamples/vulkan_samples}"
libs="${VKS_LIBS:-/var/home/armada/opencode/out/vksamples}"
out="${OUTDIR:-$repo/results/vksamples}"
names="${3:-${NAMES:-$out/names.txt}}"
frames="${FRAMES:-40}"
tmo="${TIMEOUT:-45}"

mkdir -p "$out/shots/$arm" "$out/logs/$arm" "$out/tmp/$arm" "$src/output/images/$arm"
summary="$out/summary-$arm.tsv"
: > "$summary"

cd "$src" || exit 1
unset VK_ICD_FILENAMES
export VK_DRIVER_FILES="$icd"
export LD_LIBRARY_PATH="$libs"

n=0
while IFS= read -r name; do
	[ -n "$name" ] || continue
	n=$((n + 1))
	tmp="$out/tmp/$arm/$name"
	rm -rf "$tmp"
	mkdir -p "$tmp"
	rm -f "output/images/$arm/$name.png"
	t0=$(date +%s)
	TMPDIR="$tmp" timeout -k 2 "$tmo" "$bin" sample "$name" \
		--benchmark --stop-after-frame "$frames" --hideui --headless-surface \
		--screenshot 25 --screenshot-output "$arm/$name" \
		> "$out/logs/$arm/$name.log" 2>&1
	rc=$?
	t1=$(date +%s)
	shot=-
	if [ -f "output/images/$arm/$name.png" ]; then
		shot=$(sha256sum "output/images/$arm/$name.png" | cut -d' ' -f1)
		mv "output/images/$arm/$name.png" "$out/shots/$arm/$name.png"
	fi
	bench=$(grep -a 'Benchmark for .* completed' "$out/logs/$arm/$name.log" | tail -1 | sed 's/^.*completed in //')
	leak=$(grep -ac 'Total device memory leaked: 0 bytes' "$out/logs/$arm/$name.log")
	printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$name" "$rc" "$((t1 - t0))" "$shot" "${bench:--}" "$leak" >> "$summary"
	printf '[%3d] %-36s rc=%-3s %2ss shot=%s\n' "$n" "$name" "$rc" "$((t1 - t0))" "${shot:0:12}"
done < "$names"
