#!/bin/bash
# Probe battery against one ICD: exit code plus the decisive output line per probe.
#
#   scripts/probe-battery.sh <dir-with-freedreno_icd.hostout.json> <output-file>
#
# The list is every probe in tests/ that has a binary under $PROBE_DIR.  It deliberately does
# NOT include a740-pass-continue-clean-probe: that source was replaced by
# a740-b2i-ccu-clean-probe in f86b95f, because it recorded vkCmdCopyBufferToImage inside a
# render pass instance, which VUID-vkCmdCopyBufferToImage-renderpass forbids.  A stale binary
# of it can still sit in $PROBE_DIR; running it reports the illegal shape, not the driver.
#
# A FAIL here is a verdict about a shape, not automatically a regression: compare the same
# probe against the unpatched baseline (out/stock27) before reading anything into it, and
# re-run it twice on the same library - a count that moves between runs of one library says
# the shape is not deterministic, which is a different finding from a difference between arms.
set -u

PROBE_DIR="${PROBE_DIR:-/var/home/armada/opencode/build}"

# a740-d32s8-attach-clear-probe also carries the shapes that read an attachment after
# vkCmdEndRenderPass with no dependency, which are not a statement about any driver (see
# results/d32s8-attach-clear-probe.log). Only its legal family belongs in a gate.
export D32_LEGAL_ONLY=1
export D32_REPEATS="${D32_REPEATS:-3}"

icd="$1"
out="$2"
: > "$out"

for p in a740-b2i-ccu-clean-probe a740-blit-regions-probe a740-buffer-image-regions-probe \
         a740-clear-attach-route-probe a740-clear-attachments-probe a740-copy-buffer-regions-probe \
         a740-copy-mutable-probe a740-d32s8-attach-clear-probe a740-depth-clear-mips-probe \
         a740-depth-sample-probe \
         a740-dyn-tiling-memo-probe \
         a740-format-list-base-probe a740-gmem-store-layers-probe a740-image-clear-ranges-probe \
         a740-image-copy-regions-probe a740-lazy-transient-probe a740-lrz-clear-probe \
         a740-lrz-tile-probe \
         a740-mem-retention-probe \
         a740-msaa-store-layers-probe a740-nv12-plane1-copy-probe \
         a740-offset-wrap-probe a740-query-reset-probe a740-secondary-dirty-probe \
         a740-sparse-layout-gate-probe a740-sparse-unbind-probe \
         a740-twolayer-draw-probe a740-unaligned-i2b-probe \
         a740-ubwc-list-clearval-probe \
         a740-zero-draw-rp-probe; do
   if [[ ! -x "$PROBE_DIR/$p" ]]; then
      printf "%-34s %s\n" "$p" "NOT BUILT ($PROBE_DIR/$p)" >> "$out"
      continue
   fi
   o=$(VK_DRIVER_FILES="$icd" "$PROBE_DIR/$p" 2>&1); rc=$?
   printf "%-34s exit=%-3s %s\n" "$p" "$rc" \
      "$(echo "$o" | grep -iE 'RESULT|PROBE|PASS|FAIL|bad_|mismatch' | tail -1)" >> "$out"
done

cat "$out"
echo "PASS=$(grep -c 'exit=0  ' "$out") of $(grep -c . "$out")" >> "$out"
tail -1 "$out"
