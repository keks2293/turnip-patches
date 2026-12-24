# Dropped patches

The 2026-12-19 audit re-checked every file in the release and candidate sets. Where a
patch no longer had a confirmed reason to be in a recipe, it was taken out of the set and
its file moved here. A second pass the same day applied the conformance rule to the
remaining release set: a patch whose only justification is a shape or call the
Specification forbids, or a device quirk whose necessity on `a7xx_gen2` was not proven,
was taken out too. These files are **records only**: they are in no stack, no release
bundle and no build recipe, and `scripts/patch-index.py` does not lint their archived
headers. Their numbers are not reused.

Kept: the files of `patches/RELEASE-STACK.txt` and the candidates in
`patches/candidate/` (the counts in the paragraphs below are as of that audit).

## Dropped after measurement: `0072` (2026-12-23)

| patch | why it was dropped |
|---|---|
| `0072-turnip-ccu-clean-only-when-dirtied.patch` | Gated the speculative end-of-command-buffer `CCU_CLEAN_COLOR`/`CCU_CLEAN_DEPTH` pair on a `ccu_dirty` memo. Its synthetic empty-command-buffer win (-303 ns per empty command buffer, -3.70% on 64 and -4.08% on 128) did not translate to real workloads: the instruction-counted census over all 115 Vulkan-Samples (84 driver-running headless samples plus the four standalone `hello_triangle*`) saw 808 clean command buffers of 3 193, saving 1 069 event writes, an upper bound of 0.245 ms over 29.65 s of 40-frame benchmarks (0.0008%), 225 of the 261 full pairs in `multi_draw_indirect` alone. `gpu-ratemeter` reported 0.0% median deltas on all four tests. The change was dropped from the release set; the file is kept here as the record. |

## Restored on 2026-12-19 (not in this directory)

The provisional-drop review re-measured `0011` and `0012` (the UBWC compat-table rows for
R16/packed-10-bit and the `_SFLOAT` classes) on the current line and restored both to the
release set: all five vkd3d TYPELESS classes plus R16 keep UBWC on their lists, the 90-line
roundtrip matrix is unchanged (0 MISMATCH), the new `tests/a740-ubwc-list-clearval-probe.c`
passes both clear paths, and `tests/a740-ubwc-clear-bw-bench.c` prices the kept compression
at -64.4% (1024x1024 R32G32B32A32) and -33.6% (4096x4096 R16) per clear, ABBA at the top
pstate. That is a measured win with no conformance delta, which is the restore criterion;
the commits are `tmp-audit-restore` d31063b2285 and 997701e281f (after the
2026-12-20 message cleanup; they were a9ef03cbfac and 2a296d1008f after the
move onto `7b0e7e5b942`, and 82fc1c3da0c and 363c68b596c before it) and the line is built as
`out/audit-conformance-44-newbase`. No game/vkd3d-app A/B was run: the bench is a synthetic
clear-traffic proxy.

## From the release set: conformance and unproven-quirk drop (4)

| patch | why it was dropped |
|---|---|
| `0008-turnip-gen2-generic-clear.patch` | Added `QCTDD12766770` to `a7xx_gen2` and a per-pass gate around generic clear. The quirk's necessity on `a7xx_gen2` was not proven, and the gate existed only to hide a bottom-band loss seen when a barrier-less pass chain violates the Specification's ordering rules; canonical reachable shapes pass on upstream, which enables `has_generic_clear` on all A7XX without this patch. |
| `0013-turnip-b2i-ccu-clean.patch` | Added a deferred CCU color clean after `vkCmdCopyBufferToImage` on A7XX. The shapes with the barrier Vulkan requires already pass on stock; the change only hardened against an application omitting a required dependency. |
| `0075-turnip-sparse-unbind-report-guard.patch` | Guarded an address-binding report for a NULL buffer memory binding. `vkBindBufferMemory2` with `VK_NULL_HANDLE` memory is invalid usage (VUID-VkBindBufferMemoryInfo-buffer-01030 and -memory-parameter), not a spec gap. |
| `0077-turnip-sparse-image-unbind-guard.patch` | Guarded a NULL image memory binding without swapchain info. `vkBindImageMemory2` with `VK_NULL_HANDLE` memory and no swapchain struct is invalid usage (VUID-VkBindImageMemoryInfo-image-01045 and -pNext-01632), not a spec gap. |

## From the release set: audit drop (5)

| patch | why it was dropped |
|---|---|
| `0015-turnip-init-hw-clear-ccu-invalidates.patch` | Clears already-performed A7XX CCU invalidates from pending state in `tu_init_hw()`. The targeted run showed no stable GPU/CPU difference and the reduced line did not carry its validation; no benefit. |
| `0016-turnip-copy-image-dst-mutable-swap.patch` | Source-mutability typo fix in the copy-image swapped-format check. Unexercised in the stack and subsumed by `0018`'s rewritten direct-reinterpretation ladder. |
| `0017-turnip-copy-image-dst-mutable-ubwc.patch` | Same class of typo fix in the UBWC reinterpretation branch. Unexercised and subsumed by `0018`'s rewritten ladder. |
| `0023-turnip-narrow-secondary-dirty.patch` | Narrows the dirty reset after `vkCmdExecuteCommands()` to a fixed mask. The safety of dropping the full reset on a reused secondary was not established; dirty-secondary state is left to the kept handling instead. Re-measured on the 2026-12-19 line: probe PASS but the secondary A/B shows -0.9% gpu inside a 313 ns floor (verdict "same") - no measured win, the drop stands. |
| `0061-turnip-tile-end-wfi-default-off.patch` | Drops the tile-end `CP_WAIT_FOR_IDLE` by default. It has a synthetic bench win on one A740 line, but the risk rests on msm preemption granularity that is only argued for that measured configuration and has no wider validation; retired with the default wait restored. |

## From the candidate set (9)

| patch | why it was dropped |
|---|---|
| `0034-turnip-staged-copy-batch.patch` | Stale export written against an older `tu_clear_blit.cc`; does not apply to this base. Its region-loop work is replaced by release `0068`. |
| `0038-turnip-query-reset-write-coalesce.patch` | Stale export; does not apply to this base. |
| `0040-turnip-image-copy-region-setup.patch` | Superseded by release `0068`, the hand merge of `0034` and `0040` for `vkCmdCopyImage2`. |
| `0042-turnip-gmem-store-layer-setup.patch` | Superseded by candidate `0069`, the re-export of the same store-layer setup onto the current line. |
| `0045-turnip-image-clear-range-setup.patch` | Superseded by combined candidate `0047`, which carries both clear-range hoists. |
| `0046-turnip-depth-clear-range-setup.patch` | Superseded by combined candidate `0047`. |
| `0052-turnip-lrz-flip-once-per-tile-loop.patch` | The functional gate it targeted is closed/unreachable; the GPU measurement was null (and the patch was not in a tested line). Re-measured on the 2026-12-19 line: probe 16/16 PROBE-PASS, but the RD census of base vs patch-only build shows packet-identical streams (the per-tile flip branch is not executed by the vehicle on this line), so no packet saving is reachable here either; the drop stands. |
| `0065-turnip-bin-ambles-per-submit.patch` | Built on a false premise and measured overhead; the per-submit AMBLE hoist is not a win. |
| `0070-turnip-generic-clear-pass-gate.patch` | Pre-fold export of the per-pass `generic_clear` gate, now itself dropped with `0008`; the gate is in no recipe. |
