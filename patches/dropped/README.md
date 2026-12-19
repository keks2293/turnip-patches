# Dropped patches

The 2026-12-19 audit re-checked every file in the release and candidate sets. Where a
patch no longer had a confirmed reason to be in a recipe, it was taken out of the set and
its file moved here. These files are **records only**: they are in no stack, no release
bundle and no build recipe, and `scripts/patch-index.py` does not lint their archived
headers. Their numbers are not reused.

Kept: the 47 files of `patches/RELEASE-STACK.txt` and the 9 candidates in
`patches/candidate/` (`0030`, `0033`, `0039`, `0047`, `0069`, `0076`, `0078`, `0079`,
`0088`).

## From the release set (7)

| patch | why it was dropped |
|---|---|
| `0011-turnip-ubwc-compat-r16-and-10bit.patch` | Adds R16 and packed-10-bit rows to `fd6_ubwc_compat_mode()` from a blob-observed ceiling and a probe test; the compat-table claim was not confirmed beyond that and was retired with the audit. |
| `0012-turnip-ubwc-compat-sfloat-int.patch` | Adds `_SFLOAT` rows to the integer UBWC compat classes against the stock comment that the blob allows them on a630, not a660; the a660 compat behaviour was not confirmed, so it was retired. |
| `0015-turnip-init-hw-clear-ccu-invalidates.patch` | Clears already-performed A7XX CCU invalidates from pending state in `tu_init_hw()`. The targeted run showed no stable GPU/CPU difference and the reduced line did not carry its validation; no benefit. |
| `0016-turnip-copy-image-dst-mutable-swap.patch` | Source-mutability typo fix in the copy-image swapped-format check. Unexercised in the stack and subsumed by `0018`'s rewritten direct-reinterpretation ladder. |
| `0017-turnip-copy-image-dst-mutable-ubwc.patch` | Same class of typo fix in the UBWC reinterpretation branch. Unexercised and subsumed by `0018`'s rewritten ladder. |
| `0023-turnip-narrow-secondary-dirty.patch` | Narrows the dirty reset after `vkCmdExecuteCommands()` to a fixed mask. The safety of dropping the full reset on a reused secondary was not established; dirty-secondary state is left to the kept handling instead. |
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
| `0052-turnip-lrz-flip-once-per-tile-loop.patch` | The functional gate it targeted is closed/unreachable; the GPU measurement was null (and the patch was not in a tested line). |
| `0065-turnip-bin-ambles-per-submit.patch` | Built on a false premise and measured overhead; the per-submit AMBLE hoist is not a win. |
| `0070-turnip-generic-clear-pass-gate.patch` | Pre-fold export of the per-pass `generic_clear` gate, which now lives in release `0008` (completed 2026-12-19 for the store path and dynamic-inheritance secondaries). |
