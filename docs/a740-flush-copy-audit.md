# A740 Flush / Copy / Blit Audit (non-DGC)

Date: 2026-11-29  
Scope: general Turnip cache-flush, copy, blit, clear, resolve, and state-boundary paths for Adreno A740 / A7xx gen2. DGC is excluded.  
Baseline inspected: `/tmp/opencode/mesa27-a740-opt`, branch `a740-opt`, commit `1b007224a0a`.

## Verdict

The flush machinery is mostly conservative for real hardware reasons, and several attractive-looking flush eliminations are load-bearing. The only low-risk patch identified in this pass is a small cache-state bookkeeping fix in `tu_init_hw()`:

- On A7xx and newer, `tu_init_hw()` emits CCU color invalidate, CCU depth invalidate, LRZ invalidate, UCHE invalidate, and WFI at the start of every primary general command buffer.
- `tu_cache_init()` still leaves `TU_CMD_FLAG_ALL_INVALIDATE` in `pending_flush_bits`.
- The existing cleanup after `tu_init_hw()` clears only `WAIT_FOR_IDLE` and `CACHE_INVALIDATE`.
- As a result, the first later flush can emit another redundant `CCU_INVALIDATE_COLOR` and `CCU_INVALIDATE_DEPTH` pair even though the beginning of the command buffer already performed the equivalent invalidation.

This is a small, local, low-risk reduction in redundant invalidates. It does not change barrier semantics, does not rely on kernel changes, and does not affect secondary command buffers because the cleanup is inside `tu_init_hw()`, which is only used for primary general command buffers.

## A740 Property Notes

Some audit rows are irrelevant on A740:

| Property | A740 value | Source | Consequence |
|---|---:|---|---|
| `a7xx_gen2` | yes | `src/freedreno/common/freedreno_devices.py:815-847`, FD740 entry around `:1231-1252` | A740 uses gen2 props, not gen3. |
| `ubwc_coherency_quirk` | false on gen2 | gen3-only at `:863` | The a750-specific UBWC/compute barrier `CACHE_CLEAN` hack in `tu_barrier` does not fire on A740. |
| `QCTDD10497382` RT workaround | commented false on gen2 | `:846` | The heavy RTU workaround path is not an A740 lever. |
| `subpass_fence_cleans_resolve` | false on gen2 | gen3-only at `:877` | Gen3-style weaker subpass-fence logic is not directly applicable. |
| `has_generic_clear` | true locally | `:832-840` | A740 uses generic clear except the r8g8/quirk gate. |
| `QCTDD12766770` | true locally | `:832-840` | r8g8 fast-clear compatibility gate is intentional. |

## Command Buffer / Cache Flush Table

| Place | Current behavior | Why conservative | Candidate? | Risk | Required validation | Expected benefit |
|---|---|---|---:|---:|---|---|
| `tu_cache_init()` + `tu_init_hw()` (`tu_cmd_buffer.cc:2471-2480`, `:2503-2504`, `:4484-4489`) | Begin command buffer starts with `pending_flush_bits = ALL_INVALIDATE`; `tu_init_hw()` performs invalidates but only clears `WAIT_FOR_IDLE | CACHE_INVALIDATE`. | Historically written around the old A6xx path where only UCHE invalidation was performed. | Yes, selected. | Low. Only clears bits whose invalidates were already emitted in the same primary cmdbuf prologue. | CTS command buffer and pipeline tests, targeted split-renderpass tests, packet-count diff. | Removes redundant `CCU_INVALIDATE_COLOR` and `CCU_INVALIDATE_DEPTH` pairs before the first natural flush. |
| `tu_EndCommandBuffer()` (`tu_cmd_buffer.cc:5465-5491`) | Always cleans pending and forces `CCU_CLEAN_COLOR | CCU_CLEAN_DEPTH` at non-suspended cmdbuf end. | Kernel only flushes UCHE across submits; driver does not know if this cmdbuf is the last in a submit; next primary starts with CCU invalidates. | Partial, but not first patch. | Medium-high. Dropping end cleans without robust dirty tracking, including secondaries, can cause silent data loss. | Multi-primary submits, split renderpass, CTS command buffer tests, `TU_DEBUG=flushall` A/B. | Low-moderate: usually a few event writes per cmdbuf. |
| `tu_CmdExecuteCommands()` prologue and end (`tu_cmd_buffer.cc:6486-6495`, `:6726`, `:6735-6748`) | Flushes all pending before secondaries, then reinitializes cache state and sets `state.dirty = ~0u`. | Secondary cmdbufs are recorded independently; draw-state group IDs can be stale; cache domains may need to be drained. | Not first patch. | Medium-high. Incorrect narrowing causes stale draws, bad state, or visibility bugs. | `dEQP-VK.api.command_buffers.*`, DXVK split-renderpass traces, command-stream byte diffs. | Moderate only for execute-heavy clients; vkd3d-proton mostly uses primary cmdbufs. |
| `tu_emit_cache_flush_renderpass()` early-out (`tu_cmd_buffer.cc:627-632`) | If any `TU_DEBUG` bit is set, the early-out is bypassed on every draw. | Lets debug modes such as `flushall` and `syncdraw` affect in-renderpass flushes. | Not necessary. | Low, but only improves measurement fidelity. | `TU_DEBUG=flushall` packet equivalence. | Debug-only; not a normal game win. |
| `tu_flush_for_stage()` (`tu_cmd_buffer.cc:6293-6330`) | Certain reverse-order barriers force full `WAIT_FOR_IDLE`; `ALL_INVALIDATE` presence can promote stage. | Ordering bugs on this hardware are usually hangs or rare stale-data failures; stage translation is intentionally conservative. | Closed by the 0027 census; see below. | Would be medium-high if weakened. | Full sync CTS, hang detection, targeted games; none needed because no semantic patch was made. | No safe narrow reduction found; see `results/wfi-census.log`. |
| `tu_init_hw()` full prologue (`tu_cmd_buffer.cc:2466-2513`) | Every primary general cmdbuf emits invalidates, WFI, `SP_UPDATE_CNTL`, WFI, static state. | Preemption and per-cmdbuf independence require a known-good base state. | Not first patch. | Medium-high. Preemption and autotune interact here. | Multi-primary submits, preemption latency tracing, autotune paths. | Moderate for many-small-cmdbuf workloads. |
| `tu_flush_for_access()` (`tu_cmd_buffer.cc:5797-5923`) | Cross-domain reads force pending cleans; writes mark broad invalidates pending. | Cross-domain coherence and CCU clean-before-invalidate behavior are mandatory. | No, mostly not. | High if weakened. | Sync CTS and targeted repros. | The existing design is already reasonably tight. |
| `tu_barrier()` UBWC coherency quirk (`tu_cmd_buffer.cc:10716-10743`) | On `ubwc_coherency_quirk`, shader-stage barriers force UCHE clean. | a750/gen3 fast-clear UBWC coherence bug. | No for A740. | n/a. | n/a. | A740 gen2 does not have this quirk. |
| Dead `bv_flush_bits` (`tu_cmd_buffer.h:290`) | Field declared but not referenced. | Old or abandoned BV-side cache split. | Yes as a separate zero-risk cleanup. | Zero. | Compile only. | Cosmetic only. |
| `tu_CmdEndRenderPass2()` flush merge (`tu_cmd_buffer.cc:10455-10457`) | Merges `renderpass_cache.pending_flush_bits`, not emitted flush bits. | Presumed all in-renderpass flush bits are drained by draws or stores. | Audit smell, not a perf candidate. | Unknown correctness smell. | Add assert and run CTS. | Zero unless it reveals a latent bug. |

## Copy / Blit / Clear Table

| Place | Current behavior | Why it exists | Candidate? | Risk | Required validation | Expected benefit |
|---|---|---|---:|---:|---|---|
| `tu_copy_image_to_image()` staging path (`tu_clear_blit.cc:3520-3636`) | UBWC->UBWC and certain format crossings go through a staging BO and emit a full flush/WFI between halves. | Shared scratch BO and raw CCU/cache events bypass normal dependency tracking. | Not first patch. | Medium-high. Scratch aliasing or stale UBWC metadata causes visible corruption. | UBWC copy matrix, pixel-exact frame diff, staging census. | High when many staging copies happen, but needs census. |
| Unaligned image-to-buffer path (`tu_clear_blit.cc:3271-3300`) | Misaligned destination or pitch can emit one `CP_BLIT` per row/layer. | A2D source side has start-offset support; destination side does not. | Possible later. | Medium. Existing precedent uses `r3d_ops`/`R3D_COPY` for Y8 unaligned i2b. | `dEQP-VK.copy.image_to_buffer_offset.*`, odd widths, multi-image readbacks. | Moderate command-stream and CPU savings in unaligned readback patterns. |
| `tu_CmdClearColorImage()` (`tu_clear_blit.cc:4528-4551`) | Generic clear emits a front invalidate/WFI and a back clean/WFI around the clear. | Generic clear bypasses CCU; later non-CCU readers must observe the result. | Possible later. | Medium. Over-deferring the back flush can expose stale reads. | clear/image/compute CTS, targeted clear-to-compute stress. | Moderate in clear-heavy scenes. |
| `tu_CmdClearDepthStencilImage()` (`tu_clear_blit.cc:4557-4619`) | Similar front/back flush pairs, including color/depth invalidates. | Same generic-clear ordering constraints. | Possible later. | Medium. | Depth/stencil clear CTS, depth clear-to-read stress. | Moderate in depth-clear-heavy passes. |
| `store_cp_blit()` (`tu_clear_blit.cc:6005-6094`) | Per attachment/layer store path emits global cache invalidate/clean/WFI triplets. | 2D store needs clean CCU and invalidated 2D path. | Possible later. | Medium-high. Hoisting too far can reorder BR/2D dependencies. | MSAA store and resolve CTS, vkmark MSAA, game frame diff. | Moderate/high in MSAA or many-layer store paths. |
| LRZ disable and slow LRZ clear (`tu_lrz.cc:573-632`, `tu_clear_blit.cc:2476-2555`) | Some depth layouts and image operations disable LRZ or issue slow full LRZ clears with WFI. | LRZ direction/fast-clear state can become stale or unsafe. | Possible later. | Medium-high. Wrong LRZ is subtle depth corruption. | depth CTS, LRZ tracepoints, game A/B. | High in depth-heavy frames, but needs census. |
| Generic clear and conditional load/store (`tu_pass.cc:586-611`) | Enabling generic clear disables conditional load/store globally. | A generic clear can create work in bins that conditional skipping assumed empty. | Not first patch. | High. Skipping a wrong load/store produces silent corruption. | vkmark deferred/forward, custom clear-in-pass tests, game scenes. | Potentially high, but must be scene-tested. |

## Explicitly Unsafe To Remove Without New Evidence

1. **End-of-command-buffer CCU cleans.**  
   The next primary starts by invalidating CCU. If the previous primary left dirty CCU lines and the end clean is dropped, the next invalidate discards them.

2. **CCU clean-before-invalidate.**  
   `tu6_emit_flushes()` documents that invalidating CCU with dirty lines does not work. Clean/invalidate pairs are load-bearing.

3. **CCHE invalidate paths.**  
   `tu_flush_for_access()` states there are multiple incoherent CCHE copies and invalidates cannot be optimized away.

4. **Full `TU_CMD_DIRTY_DRAW_STATE` after `CmdExecuteCommands()`.**  
   Secondary command buffers can leave draw-state group tables stale from the primary's point of view.

5. **Gen2 UBWC reinterpretation tricks.**  
   Earlier experiments measured this path as closed. Only narrow same-layout copy eligibility may be revisited after census.

## Selected Patch

Implemented in `/tmp/opencode/mesa27-a740-opt/src/freedreno/vulkan/tu_cmd_buffer.cc`, inside `tu_init_hw()` after the existing pending-bit cleanup:

```c++
/* Clear pending flushes for the invalidates and wait that were just
 * performed above. On A7XX+, the prologue also invalidates the CCU
 * color/depth domains; on A6XX it only invalidates UCHE.
 */
BITMASK_ENUM(tu_cmd_flush_bits) done_flushes =
   TU_CMD_FLAG_WAIT_FOR_IDLE | TU_CMD_FLAG_CACHE_INVALIDATE;

if (CHIP >= A7XX) {
   done_flushes |= TU_CMD_FLAG_CCU_INVALIDATE_COLOR |
                   TU_CMD_FLAG_CCU_INVALIDATE_DEPTH;
}

cmd->state.cache.pending_flush_bits &= ~done_flushes;
```

Why this is the candidate:

- It only clears bits whose corresponding invalidates were already emitted by the A7xx branch of `tu_init_hw()`.
- It does not touch secondary command buffer initialization.
- It does not weaken end-of-command-buffer cleans.
- It does not change barrier ordering decisions.
- It does not clear CCHE or GMEM-specific pending bits in the first pass; those are bookkeeping-only or harder to prove and can be considered only after this narrow change is validated.
- The expected command-stream effect is narrow: later flushes in the same primary cmdbuf should stop emitting redundant initial CCU invalidates.

Current status: the source edit is in the `a740-opt` worktree and saved as `turnip-patches/patches/0015-turnip-init-hw-clear-ccu-invalidates.patch`. No build was run in this pass because Wine processes were present and the documented build rule is not to build Mesa while a game/Wine session is active.

Validation:

1. Build only.
2. Capture command streams before/after with `TU_DEBUG=3d_load` or an existing CS dump path.
3. Check that the only removed packets around cmdbuf start/first barrier are `CP_EVENT_WRITE` with `FD_CCU_INVALIDATE_COLOR` and `FD_CCU_INVALIDATE_DEPTH`.
4. Run CTS command buffer/pipeline/sync groups and at least one known vkd3d title.

## 0016: Copy-Image Swap Check (separate candidate)

`tu_copy_image_to_image()` decides whether a direct copy is possible with
`is_swapped_format(format, layout.is_mutable)`. The destination check passed
`src_image->layout[0].is_mutable`; it should use `dst_image->layout[0].is_mutable`,
because the destination image has its own layout and mutability state. The typo
came in with upstream 113cb94343c ("freedreno/fdl, tu: Allow swaps with mutable
tiled images"), which made the swap checks mutability-aware.

On stock A740 / a7xx_gen2 the branch is latent for the current mutable
BGRA8/RGBA8 and A2B10G10R10/A2R10G10B10 probe matrix: mutable + incompatible
format lists fall back to linear/UBWC-off and `layout.is_mutable` stays false, so
the earlier linear reinterpretation branches handle the copy before
`is_swapped_format()` is reached. The fix matters where src and dst mutability can
differ (gen3 / ubwc_all_formats_compatible style layouts).

Status: candidate patch `patches/0016-turnip-copy-image-dst-mutable-swap.patch`,
built as a clean candidate driver and smoke-tested: `tests/a740-copy-mutable-probe.c`
gives 0 FAIL / 0 SKIP on the baseline and on the candidate, and the existing sparse
`run-test.sh` summary is unchanged. Forcing `TU_FORCE_PROPS=ubwc_all_formats_compatible`
does reach the branch, and a diagnostic build shows the old code classifying the dst
swap with the src mutability - but that run reports 5 FAIL with and without the fix,
because gen2 UBWC reinterpretation is broken on its own (exp-1..5, exp-10). The force
run is diagnostics only, not a correctness proof.

The two adjacent UBWC reinterpretation branches below the check also read
`src_image->layout[0].is_mutable` in the dst condition. They are suspicious for the
same reason and were handled as 0017.

## 0017: Copy-Image UBWC Reinterpretation (separate candidate)

The adjacent branch in `tu_copy_image_to_image()` allows direct reinterpretation
when `!layout.ubwc || layout.is_mutable`. The dst branch checked
`src_image->layout[0].is_mutable`; it should check `dst_image->layout[0].is_mutable`.

Same latent-on-stock-A740 status as 0016: default gen2 does not set
`layout.is_mutable` for the affected mutable+incompatible cases. Candidate patch
`patches/0017-turnip-copy-image-dst-mutable-ubwc.patch` is built and smoke-tested
(copy probe 0 FAIL/0 SKIP, sparse summary unchanged).

## 0018: Copy-Image UBWC Reinterpretation By Device Capability (candidate)

`tu_copy_image_to_image()` staged every copy between two tiled UBWC images of
different formats, and the rule that decided it was spread over a seven-step
ladder mixing R8G8 tiling, swap, mutability and UBWC.

0018 puts the decision in `tu_copy_image_reinterpret()`, which answers for both
images at once: linear layouts reinterpret, tiled ones have to agree on R8G8
tiling and swap, and UBWC storage is settled by the device -
`fd6_ubwc_formats_compatible()` honours `ubwc_all_formats_compatible` (a7xx_gen3
and newer, where UBWC metadata is format-independent) and otherwise wants one
known `fd6_ubwc_compat_mode()` type for both formats. `layout.is_mutable` is out
of that last step on purpose: it is only set where `ubwc_all_formats_compatible`
already holds (`tu_image_init()`), so the property says the same thing without
borrowing a flag that really describes swap and R8G8 tiling. An incompatible
UBWC pair is reported under `TU_DEBUG=perf`; the r8g8 and swap limits stay quiet,
which is also why the census is cheap to read.

On A740 (gen2) the effective rule is the compat type, as in the first revision of
this patch. The gen3 blanket widening was reverted to the conservative
`!ubwc || is_mutable` gate, so the property is not used to bypass the compat
type here and no gen3 run is pending. Candidate
patch `patches/0018-turnip-copy-image-ubwc-compat-staging.patch`; copy probe
0 FAIL/0 SKIP, sparse summary unchanged; targeted CTS passed with 0 failures,
RE4 census found zero staging hits, and an isolated gen2 copy benchmark shows
-66.84% GPU p5 / -38.66% CPU p5 (`results/bench-0018-gen2.log`).

## 0019: GMEM Clear Loop Swap (candidate)

`tu_clear_gmem_attachments()` used to walk rect -> attachment. For N clear
rectangles and M attachments that emits the per-attachment trace markers,
`A6XX_RB_RESOLVE_GMEM_BUFFER_INFO` and `tu_flush_for_access()` M*N times, even
though only the resolve coordinates and clear packets are per rectangle.

0019 swaps the loops: each attachment is set up once, then every rect and
layer is cleared for it, then one flush and trace end close that attachment.
The resolve group's format first-use order is unchanged, so buffer IDs are not
affected. This is a command-stream size reduction, not a semantic change.

Candidate patch `patches/0019-turnip-clear-gmem-loop-swap.patch`; clean build
and persistent artifact `out/clearcs-0019/`. New probe
`tests/a740-clear-attachments-probe.c`: two RGBA8 attachments with three rects,
a two-layer multiview image with two rects, and D32_SFLOAT_S8_UINT
depth+stencil with two rects; 0 mismatches on both 0019 and the 0018c baseline.
`TU_DEBUG=gmem` confirms the GMEM path, and `TU_DEBUG=gmem,fdm` also passes. CTS
is still pending, so there is no FPS or correctness claim beyond the probe.

## 0020: GMEM Store Sync Hoist (candidate)

The slow GMEM store path calls `store_cp_blit()` once per layer. Each call
emits `FD_CACHE_INVALIDATE`, `FD_CCU_CLEAN_BLIT_CACHE` on A7xx and a WFI to
wait for GMEM writes and load/clear blits before the 2D store. None of that
wait depends on the layer's destination view or GMEM offset, so an L-layer
store emitted it L times.

0020 factors the triplet into `tu_emit_gmem_store_sync()` and emits it once
before the layer loop, passing `emit_sync=false` to each `store_cp_blit()`.
The trailing `FD_CCU_CLEAN_COLOR` after each CP_BLIT is unchanged, so the
per-store writeback semantics stay intact.

Candidate patch `patches/0020-turnip-hoist-gmem-store-sync.patch`; clean build
and persistent artifact `out/storesync-0020/`. With `TU_DEBUG=gmem,unaligned_store`
to force the slow path, the clear-attachments probe passes all three cases on
both the candidate and the 0019 baseline; the multiview case uses three layers
to exercise the hoist, and adding `fdm` also passes. Copy-mutable probe is
unchanged and the sparse log matches 0018c apart from the ICD path. The RD
dump confirms the reduction: CACHE_INVALIDATE7 13 -> 8, CCU_RESOLVE_CLEAN
14 -> 9 and CP_WAIT_FOR_IDLE 31 -> 26; see
`docs/a740-packet-count-evidence.md`. CTS is still pending.

## 0021: GMEM Clear ID Hoist (candidate)

After 0019, the clear-attachment aspect mask, pipe format, write mask and
resolve-group buffer ID are constant for the whole attachment, but were still
computed inside the rect/layer loops. For R rects and L layers that repeated
the same lookup R*L times.

0021 resolves those values once per attachment before the loops. The order in
which formats enter the resolve group is unchanged, so buffer IDs stay the
same; this is CPU-side bookkeeping reduction with no intended packet-stream
change.

Candidate patch `patches/0021-turnip-hoist-gmem-clear-ids.patch`; clean build
and persistent artifact `out/clearids-0021/`. The clear-attachments probe passes
under `TU_DEBUG=gmem`, `gmem,fdm` and `gmem,unaligned_store`, including the
three-layer multiview and D32S8 cases. Copy-mutable probe and sparse summary are
unchanged. CTS is still pending.

## 0022: Unaligned Image-to-Buffer Row Batching (candidate)

`tu_copy_image_to_buffer()` dropped to one CP_BLIT per row whenever the
destination VA or the pitch was not 64-byte aligned. The per-row path aligns
the destination base down and shifts destination X by `(dst_va & 63)`. If the
pitch is already 64-byte aligned, that X shift is the same for every row and
the pitch register can describe the whole region in one blit.

0022 takes that path only for non-rotated copies with aligned pitch and
unaligned VA. Rotated copies, unaligned pitch and the `MAX_VIEWPORT_SIZE`
overflow split keep the old behavior. No load/store synchronization changes.

Candidate patch `patches/0022-turnip-unaligned-i2b-row-batch.patch`; clean build
and persistent artifact `out/unaligned-i2b-0022/`. New
`tests/a740-unaligned-i2b-probe.c` checks aligned, unaligned-VA and unaligned
VA+pitch cases with disjoint destinations: 0 mismatches on both the candidate
and the 0021 baseline. The clear-attachments, copy-mutable and sparse summaries
are unchanged. The RD dump shows CP_BLIT 514 -> 259 over the whole probe;
see `docs/a740-packet-count-evidence.md`. CTS is still pending.

## 0024: GMEM Store Sync Batch Hoist (candidate)

0020 emits the slow-path sync triplet once per attachment. The packets wait
for GMEM writes and load/clear blits and do not depend on the destination
attachment, so a batch of slow stores could share one copy. 0024 emits the
triplet in `tu6_emit_gmem_stores()` before the resolve/store loops and passes
`emit_sync=false` to each qualifying attachment.

The hoist is deliberately narrow: A7xx+, no FDM (fast-path predicates can
choose the slow path per tile), no conditional store (the old sync sat inside
a `CP_COND_REG_EXEC` region), no MSAA (`store_3d_blit()` emits its own sync),
and no GMEM->GMEM resolve (its load blit would happen after the hoisted sync).
A shared predicate computes the fast-path decision so the caller and the store
path cannot drift. The trailing `FD_CCU_CLEAN_COLOR` after each CP_BLIT
remains per-store.

Candidate patch `patches/0024-turnip-hoist-store-sync-batch.patch`; clean build
and persistent artifact `out/storebatch-0024/`. The clear-attachments probe
passes with 0 mismatches on the candidate and the 0023 baseline under
`TU_DEBUG=gmem,unaligned_store`, and also with `gmem,fdm`. The RD dump shows
CACHE_INVALIDATE7 8 -> 7, CCU_RESOLVE_CLEAN 9 -> 8 and CP_WAIT_FOR_IDLE
26 -> 25 over the whole probe; see `docs/a740-packet-count-evidence.md`.
Copy-mutable, secondary-dirty and sparse summaries are unchanged. CTS is
still pending.

## 0025: Generic Clear State Hoist (candidate)

The A7xx generic clear path recomputed format, aspect write mask and
resolve-buffer IDs inside every rect/layer iteration. 0025 resolves them once
per attachment before the loops and passes the result to the per-layer helper.
This mirrors 0021 in the non-generic path. `tu_resolve_group_include_buffer()`
assigns IDs in the same first-use order, and no packet emission moves.

Candidate patch `patches/0025-turnip-generic-clear-state-hoist.patch`; clean
build and persistent artifact `out/generic-clear-0025/`. The clear-attachments
probe passes under `gmem,unaligned_store` and `gmem,fdm`; copy, secondary and
sparse summaries are unchanged. RD packet counts are identical to 0024, so
this is a CPU-only reduction. CTS is still pending.

## 0026: Generic Clear Layer Setup Hoist (candidate)

After 0025, single-plane generic clears still emitted clear color and event
setup once per layer. 0026 emits those invariant registers once per rect and
leaves image refs, GMEM base and `CCU_RESOLVE` per layer. D32S8 keeps its setup
per layer so the interleaved depth/stencil resolve order is unchanged.

Candidate patch `patches/0026-turnip-generic-clear-setup-hoist.patch`; clean
build and persistent artifact `out/generic-packets-0026/`. The
clear-attachments probe passes under `gmem,unaligned_store` and `gmem,fdm`;
copy, secondary and sparse summaries are unchanged. The RD dump shows
`RB_RESOLVE_CLEAR_COLOR_DW0` 24 -> 16, `RB_RESOLVE_OPERATION` 30 -> 22,
`RB_RESOLVE_CNTL_0` 30 -> 22 and `RB_RESOLVE_GMEM_BUFFER_INFO` writes 28 -> 20,
while `CCU_RESOLVE` and `RB_RESOLVE_SYSTEM_BUFFER_INFO` stay at 42 and 34.
See `docs/a740-packet-count-evidence.md`. CTS is still pending.

## 0027: WFI census (negative diagnostic result)

A diagnostic-only patch adds `TU_DEBUG=wfi_census` to `tu_flush_for_stage()`
(call site + raw stage masks) and to `tu_cs_emit_wfi()` /
`tu6_emit_flushes()` (emission site + packet kind). Patch:
`patches/diag/0027-wfi-census.patch`; runner: `scripts/run-wfi-census.sh`;
curated log: `results/wfi-census.log`. The driver was built from
`dc235840b19` in podman and copied to `out/wfi-census/`; `.so` sha256
`cdbf59e0822bb7000be72dc49360a8794f1598e06a59ab54585d02674c492c95`.

On the deterministic `cmdbuf` workload the request census finds 7072
`promote-src-all-invalidate`, 7072 `reverse-bv-wfi` from the renderpass start
barrier, and 7072 `reverse-bv-wfi` from an explicit
`COLOR_ATTACHMENT_OUTPUT -> ALL_COMMANDS` barrier. Counts are exactly
`32 * 221`. The packet census finds 14144 `flush:main` WFI, 14144 prologue
WFI, 7072 clear-front WFI, 442 benchmark timestamp WFI and 7072 subpass
fences. Thus the reverse-wait requests map 1:1 to emitted full WFI; the
promote events are only stage promotion and emit no extra packet. Other
workloads have one or two requests. No `wait_for_br` packet is emitted in this
configuration.

Neither class is a safe narrow candidate:

- The start barrier comes from an `UNDEFINED` attachment layout and emits an
  incoherent CCU clean/invalidate set. The source promotion to `TU_STAGE_BR`
  and the reverse-BV full WFI are the upstream external-dependency path. The
  per-command-buffer prologue WFI happens before this clean, so it cannot
  replace the later wait.
- The explicit barrier has `dstAccess=MEMORY_READ`, which maps to broad
  sysmem/UCHE/CCU/CCHE/RTU read domains. Its `BR -> BV_CP` reverse WFI
  satisfies the execution dependency and the invalidates needed for later
  reads. The renderpass end barrier (`ALL_COMMANDS -> BOTTOM_OF_PIPE`) emits
  no WFI, so there is no redundant end-of-pass wait to remove.
- Packet-level data also closes the refactoring hypothesis: there is no hidden
  double emission to fold. Splitting policy from emission can improve
  readability or enable table tests, but it cannot reduce the packet stream by
  merging requests that already coalesce before emission.

No driver semantic change was made. The WFI-reduction line is closed as a
negative diagnostic result; debug-log timings in the log are not performance
evidence.

## Next Candidates After This Patch

1. Run CTS on the clear/copy/sync/command-buffer groups before claiming 0019-0026 as wins; keep the generic staging-census idea retired (RE4 found zero hits).
2. 0023 covers `CmdExecuteCommands()` dirty narrowing with a fixed mandatory mask. The targeted graphics/compute secondary probe plus the tessellation and valid dynamic-rendering suspend/resume probe (`results/secondary-tess-suspend-0023.log`) close the coverage gap; no new state-loss or GMEM-path regression was found.
3. Consider coalescing the trailing per-store `FD_CCU_CLEAN_COLOR` only after a packet-level baseline and MSAA/layer CTS coverage.
4. D32S8 generic clear still emits depth/stencil setup per layer; collapsing it needs a separate plane-loop restructure and CTS coverage.
5. Do not reopen the WFI-reduction line without a new call-site argument. The 0027 request and packet census shows that the heavy `cmdbuf` WFIs are semantically loaded start/explicit barriers with 1:1 request-to-packet mapping, not redundant reverse waits.
6. The forced non-generic GMEM clear control is closed: 0025 and 0026 both pass the three-layer/multiview/D32S8 clear probe with `TU_FORCE_PROPS=no_has_generic_clear` (`results/nongeneric-clear-0026.log`). D32S8 generic clear plane-loop restructuring remains a separate candidate.
