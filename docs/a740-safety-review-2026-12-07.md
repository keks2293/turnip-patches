# A740 Turnip line: safety review, 2026-12-07

The correctness counterpart to `docs/measurements.md`. The optimisation line is priced per change and
gated on pixels; this is the written attempt to find the failures the pixel gates cannot see. It
exists because two defects already passed every gate the line had:

- `0008` shipped a per-pass generic-clear decision whose predicate was wider than the shape it was
  measured on; the failure is a missing band of the colour clear, which no gate in the line covered
  (`p65` withdrawn).
- candidate `0071` cleared its per-image LRZ memo in `tu_image_bind()`, but a sparse rebind does not
  go through that function, so the memo could stay set over bytes the driver did not own.

Neither was caught by a probe. Both were caught by reading. This review reads.

## The instrument

`docs/a740-safety-lens.md`, written for this review. Five failure classes, calibrated on the two
defects above:

- **A** - the predicate is wider than the shape the change was measured on.
- **B** - cached state with no invalidation path.
- **C** - a writer the model of the code does not know about.
- **D** - a shape or view assumption that the API allows to differ.
- **E** - lifetime and ordering: the code assumes something that is not guaranteed.

The rule that governs the whole document: **a reviewer's finding is a hypothesis until it is
confirmed in the tree.** A finding that cannot be confirmed is recorded, not acted on, and a
confirmed hole is fixed *and* given a gate *and* priced (or the price is stated as zero with the
reason). Narrowing the driver on an unconfirmed reading costs performance and buys no correctness.

## Scope and method

Five read-only reviewers, one per group of the shipped line, all against the same tree
(`/var/home/armada/opencode/mesa27-amble0065`, branch `candidate-0071`, HEAD `22358ac37db` = release
`release-27.0.0-p67` plus the unshipped LRZ memo). Their reports are stored verbatim, before any
editing, under `results/safety-review-2026-12-07/`:

| group | patches | findings | report |
| --- | --- | --- | --- |
| formats, UBWC, mutable, sparse | 0004 0005 0006 0009 0010 0011 0012 0014 0016 0017 0018 0050 0051 0064 | 10 | `raw-formats-ubwc-mutable-sparse.txt` |
| clear, CCU, generic clear | 0008 0013 0015 0019 0021 0025 0026 + candidate 0033 | 6 | `raw-clear-ccu.txt` |
| render pass, LRZ, tile, autotune | 0023 0053 0056 0057 0058 0059 0060 0061 0066 + candidates 0030 0039 0052 0071 | 8 | `raw-renderpass-lrz-autotune.txt` |
| copy, blit, store hoists | 0020 0022 0024 0036 0037 0041 0048 0062 0068 + candidates 0034 0038 0040 0042 0045 0046 0047 0069 | 3 | `raw-copy-blit-store.txt` |
| Android import, props, image patches | `android/0901`, `android/0902`, 0007, armada 0001-0003 | 9 | `raw-android-import-props.txt` |

The Android group was reviewed first and in most depth: the only published artefact is
`27.0.0-devel-android-p67`, no Bionic runtime exists here, and the library has never been executed, so
static reading is the only instrument available for it.

What follows is my verification, finding by finding, in the order the actions were taken.

## 0901 (the published Android artefact): three holes fixed, four recorded

All seven findings confirmed in code. The three that need no device to fix became
`patches/android/0903-android-gralloc-aimapper-import-checks.patch` (requires 0901; the stack
`patches/stacks/android-both-p68.txt` of that hour was `android-both-p67` + 0903).

**Withdrawn later the same day, at the user's decision.** No difference was seen on the device with
the import, so it is out of the Android build path: `scripts/build-line.sh android` composes the
release set plus `patches/android/0902` only, and the two files named above were deleted from
`patches/android/`. What is *not* undone: the branch `android-both-p68` (commit `df88f50d6a6`), the
library built from it and quoted below, the older `android-both*` branches and the tag
`27.0.0-devel-android-p67`. The analysis stays, because three of the seven findings are properties of
that imported code rather than of this repository's arrangement, and the next fork bump imports the
same functions: a hole that is documented and not built is still better than one that has to be found
again.

1. **int64 to int without a check** (`u_gralloc_aimapper.c`, the plane loop). The mapper reports
   `offsetInBits`/`strideInBits` per plane as int64 from another process;
   `u_gralloc_buffer_basic_info` stores int. A negative or > INT32_MAX value narrowed to a smaller
   or negative number, which `tu_image.cc` then fed to `fdl6_layout_image` as an offset into the
   dma-buf. Both fields are now range-checked and the import fails with a log line. **Verified**:
   the narrowing is the one at the plane loop, and the same truncated values feed both the layout
   and the UBWC plane signature.
2. **Compression decided from the metadata name.** `compr_value != 0 || strcmp(compr_name, the
   standard name) != 0` calls an unnamed ExtendableType carrying value 0 - a legal encoding of
   "none" - compressed, after which Mesa writes UBWC metadata over the first rows of a linear
   buffer. Now only the value counts. **Verified.**
3. **The meta-first collapse ran for any format.** QTI's mapper describes a UBWC buffer as two
   planes, metadata first; Mesa's generic path rejects that as disjoint, so the backend merges them
   into one compressed plane with the data plane at offset 0 and fdl recomputing the layout. For a
   YUV buffer planes 1 and 2 are pixel data, not metadata, so the merge left both chroma planes at
   offset 0, dropped the third plane's offset, and `vk_android.c`'s YVU420 handling permuted the
   zeros. The merge is now limited to a whitelist of single-plane RGB formats. **Verified**, and
   the whitelist was then reduced to the identifiers the tree's `include/drm-uapi/drm_fourcc.h`
   actually declares - the first draft named `DRM_FORMAT_A2R10G10B10` and `DRM_FORMAT_L8`, which
   exist in Mesa's `PIPE_FORMAT_*` vocabulary but not there, and the Bionic build failed on them.

Evidence for 0903: applies onto `release-27.0.0-p67` in a fresh worktree and reproduces the tree the
change was written in byte for byte; the Bionic build of the p68 stack completes
(`android api 35, kgsl, HMI exported, git-df88f50d6a`, sha256
`0b7a969cbe36d7885898dcdb278f389bce80756dbd4e5dfe2ac01143a12e1360`). Nothing here is measured:
there is still no device.

Recorded, not fixed, with the reason each needs a device rather than a check:

4. The collapse discards the mapper's data-plane offset and lets fdl recompute the whole UBWC
   layout; correct only if fdl's metadata size equals what the allocator reserved (observed once,
   128x672 on A840 RGBA 1216x2688). A cross-check against the reported offset and
   `SMT_ALLOCATION_SIZE` is the fix, and it needs a real allocator to calibrate against.
5. `u_gralloc_fallback.c` no longer requires the `'gmsm'` magic word that proves a vendor handle
   carries an msm UBWC flag: every handle with two or more vendor ints is now read through the msm
   ABI. The correct replacement is a positive per-ABI check, which cannot be written without the
   ABIs it would distinguish.
6. `U_GRALLOC_TYPE_AIMAPPER` is tried before `u_gralloc_qcom` on every Android device, one-shot at
   create, with no per-buffer fallback; on A740, where the qcom backend read the gmsm word
   correctly, this is a regression to linear-imported UBWC. This is a product decision about which
   devices the artefact targets, not a bug to fix blind.
7. The vendor UBWC usage bit is ORed into the `GetPhysicalDeviceImageFormatProperties2` answer after
   the probe ran with the unmodified usage, so an A8XX app can be told a swapchain is allocatable
   when it is not. Dead on A740 (`chip == A8XX` only) and unmeasurable here.

## armada/0001: a real ordering hole, in the image patches rather than in a Turnip release

`patches/armada/0001-disable-turnip-sparse-sync.patch` zeroes `extra_wait_count` and
`extra_signal_count`. **Verified** in `tu_knl_drm_msm.cc`: those two counts are the only edges between
`vkQueueBindSparse` page-table updates and command work on the same graphics queue - the GFX submit no
longer signals `gfx_syncobj @ ++queue->gfx_timepoint`, and `DRM_MSM_VM_BIND` no longer waits on it,
which is why the patch also makes `gfx_timepoint` dead. Sparse residency is advertised by 0004/0051,
so the queue can in principle be used as one queue; an unmap/remap then yanks page tables under
in-flight draws.

It is not in any Turnip release stack: `patches/RELEASE-STACK.txt`, `patches/stacks/*` and
`scripts/make-release.sh` exclude `patches/armada/` by design - those three are device-image patches
substituted into a distro's Mesa spec (`image-build/build.sh`, Patch9001-9003). So `27.0.0-devel-p67`
and `27.0.0-devel-android-p67` do not contain it. The ArmadOS image does, and so does anything built
from that spec. The fix is the one the reviewer states: keep one ordering edge through a fence-fd
chain into the bind submit instead of zeroing both counts. Not done here because it changes a
different repository's artefact and needs a device to gate; recorded so that the next person to
rebuild the image does not rediscover it as a mystery hang.

## 0008 and 0013: the probes ran, two findings are not correctness bugs

**0008's per-pass gate does not exist for dynamically inherited secondaries.** Verified:
`pass->generic_clear` is assigned only in `tu_render_pass_cond_config()`, called from the two
render-pass creation paths (`tu_pass.cc:1407`, `:1919`); `tu_setup_dynamic_inheritance()`
(`tu_pass.cc:1926`) builds `cmd_buffer->dynamic_pass` and never calls it, and a secondary with
dynamic-rendering inheritance points `state.pass` at that struct (`tu_cmd_buffer.cc:4743`, `:7495`).
`tu_CmdClearAttachments` then reads `cmd->state.pass->generic_clear` (`tu_clear_blit.cc:6193`) from a
zeroed field. The code cannot see the primary's decision, which is exactly the class B shape.
Measured: `tests/a740-clear-attach-route-probe.c` (results/clear-attach-route-0008.log) - 8 arms,
inline against secondary in each of four pass/geometry combinations, 96 case-runs, on the ship line and
on stock, in both forced render modes - 0 mismatches. The secondary never disagrees with its inline
twin, so the missing assignment costs performance and not pixels. It is written up as the first item of
`docs/a740-driver-optimization-backlog.md`, with the note that 0008's flag-off ABBA cannot be its size
because that vehicle records dynamic rendering.

**0008's store path bypasses the per-pass gate.** Verified: `use_generic_clear_for_image_clear()`
(`tu_clear_blit.cc:5276-5286`) still answers from the device-wide `props.has_generic_clear`, and it is
consulted at `tu_clear_blit.cc:6552` where a `BLIT_EVENT_STORE` becomes `BLIT_EVENT_STORE_AND_CLEAR`
whenever the attachment has a `clear_mask` - including a `clear_mask` that came from
`vkCmdClearAttachments` on a pass whose `generic_clear` is false. 0008's own device-table hunk makes
this site live on A740. Measured: the route probe's `gate_loads=1` arms, at whole extent and as a
bottom 96-row band of 1024, produced the expected pixels everywhere, so the band loss that made the
gate necessary is not at the store site. The finding stands as an invariant violation (the gate claims
to cover the pass, and this site does not consult it) and as a free opportunity for the narrowing
arms in backlog item 3.

**0013's deferred clean can die with the command buffer - closed: that was the probe breaking the
spec, not the driver.** The first probe written for this finding recorded `vkCmdCopyBufferToImage`
inside a render pass instance and reported the whole image stale. The command is forbidden there:

    VUID-vkCmdCopyBufferToImage-renderpass
     This command must only be called outside of a render pass instance

with the same VU on `vkCmdCopyImageToBuffer` and "Render Pass Scope: Outside" in every copy command's
Command Properties table. The two mechanisms the finding named also cannot fire in legal code:
`state.pass` is set in a secondary only with `VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT`
(`tu_cmd_buffer.cc:4728-4759`, the else branch at `:4780` leaves it NULL, so the secondary flushes
`state.cache` at its own `tu_EndCommandBuffer()`), and where it is set, `tu_CmdExecuteCommands()`
appends only `draw_cs` by contract - "the secondary command buffer can only contain draws (with no
state change before the first draw)" (`:6786`), guarded by `assert(!secondary->cs.size)` at `:6791`.
The replacement probe, `tests/a740-b2i-ccu-clean-probe.c`, tests the legal shapes instead
(results/b2i-ccu-clean-0013.log): barrier in the same command buffer, copy in a secondary without
`RENDER_PASS_CONTINUE`, copy and reader in two command buffers of one submit, in two submits, and a
group of four copies. Every verdict arm passes on the ship line *and* on stock.

What survives from the group:

  - The hazard 0013 describes is real and reproducible, but only where the application records no
    dependency: stock reads 47104 of 65536 words as they were before the copy, and the stale word is
    the pre-copy content at exactly the same index. 0013's header reads like a fix for a guaranteed
    case; when its patch file is re-exported (already an open item below) the wording should carry
    what the hardware shows: robustness against a missing barrier, plus the packet count.
  - A release build drops the content of a `RENDER_PASS_CONTINUE` secondary that contains something
    other than draws silently, because the only check is an assert. Nothing here confirms that with
    VVL - the explicit layer directory on this machine is empty - so it is recorded as a note, not a
    probed defect.

Probes for all three now exist, are built by `scripts/build-test.sh`, and pass; none of the three needs
a patch. The follow-ups are measurements, not fixes: the generic-clear decision at
`vkCmdBeginRendering` (backlog 1 and 2), and the narrowing arms for 0008's pass-wide veto (backlog 3),
each of them gated by `tests/a740-lrz-tile-probe.c` before it is believed.

The remaining three findings in that group (the gate ignoring per-subpass `unresolve_count` and
`VK_RENDERING_RESUMING`, candidate 0033's implicit `event_blit_setup` obligation, and 0013's patch
file describing coverage the tree does not have) are recorded as hypotheses: the first two cannot be
confirmed reachable without a shape the driver is known to run, and the third is a documentation
defect - the patch file must be re-exported from the commit actually shipped. That re-export now has a
second thing to carry: 0013's header states its visibility fix as if the reader were guaranteed, and
`results/b2i-ccu-clean-0013.log` shows the guaranteed shapes pass without the patch too, so the
wording should say robustness against a missing barrier plus the packet count.

## 0061: the WFI removal is wider than what was measured

**Verified in the tree.** `tu6_render_tile()` emits the per-tile `CP_WAIT_FOR_IDLE` only under
`TU_DEBUG(WAIT_TILE_END)` (`tu_cmd_buffer.cc:3977`), and the function is instantiated for every
generation the library supports: `__FD_GPU_GENS` is `A6XX, A7XX, A8XX`
(`src/freedreno/common/freedreno_common.h:20`). So the removal is on for A6XX and A8XX too, and the
measurement behind it is one A740 (results/rp-tile-end-wfi.log).

The justification in the comment - "on this unit a preemption can only be taken at the per-submit
CP_CONTEXT_SWITCH_YIELD" - is narrower than the hardware contract, and the review's external check
says so: the upstream msm preemption series for A7XX states that Adreno supports several preemption
granularities "ranging from coarse grained (ringbuffer level) to a more fine grained such as
draw-call level or a bin boundary level preemption", and that the merged implementation enables only
the **basic** level ("[PATCH 4/7] drm/msm/A6xx: Implement preemption for A7XX targets",
dri-devel, 2024-08). A bin boundary is exactly where this marker sits. The measured behaviour is
therefore a property of the *kernel level enabled here*, not of the hardware - and the Android
artefact runs KGSL, whose level is unknown and unmeasured.

That distinction is the actionable part, because it is available at run time without narrowing
anything on our device: the driver knows which kernel backend it is on
(`instance->knl->name`, `tu_device.cc:199`). Restricting the removal to the MSM backend keeps the
measured 8.4%-18% win on A740 and restores the wait on the untested KGSL path. Not implemented in
this pass: it changes a shipped patch, so it needs its own build and re-gate, and a decision about
whether that becomes p68 or waits for the Android device run.

Finding 3 of that report (nothing separates a tile's store blits from the next tile's first gmem
write, and the cited gate only covers store->load) is a shape question no reading settles:
`scripts/tile-resolve-gate.sh` needs a next tile whose attachments are cleared, not loaded, before
the wait is off by default.  **Still open.**

**Resolved later the same day, against the suggestion above.** The backend test was tried and
dropped: on msm the switch cannot land in the window at any ring count, so gating on the kernel's
answer would only have cost the win on one-ring msm, and kgsl would still be an assumption rather
than a measurement. The removal stays unconditional; what changed is that the code and the patch
header now state the level the argument rests on and the cases that would break it. See
docs/wait-tile-end-hazard.md and the "Final scope" section of results/rp-tile-end-0061-trace.log.

## 0071: one hole fixed, the price still on trial

**Fixed (class B).** The memo was cleared in `tu_image_bind()`, but a sparse rebind goes through
`tu_bind_sparse_image()` (`tu_image.cc:1695`) -> `tu_submit_add_bind()` and never binds memory to the
image, so bytes under the LRZ region could be replaced while the memo still claimed they were written.
Depth images with sparse residency get an LRZ region like any other depth image
(`tu_image.cc:847` computes it for every depth image without externally provided plane layouts;
`:831` only insists on `TILE6_3`), and the usage whitelist cannot help because a sparse image may be
created with attachment-only usage. All three sparse create flags are now excluded from
`tu_image_lrz_memo_trusted()`. Re-gated on the rebuilt library (`git-22358ac37d`, sha256
`76ab8107e4c6...`): 15/15 probes including the 13 lrz-tile cases, tile-resolve clean on both arms, and
0 of 6 RP_CHECK hashes differing at RP_AREA=1/225/899 against a fresh reference. Price not
re-measured: the predicate is false for every non-sparse image.

**Still on trial (class A): the memo's central claim.** The gate the line had could not test it:
every case in `tests/a740-lrz-tile-probe.c` contains at most one fast-clear forfeit, and the first
forfeit of a command buffer always pays the whole-LRZ write, so no existing case executed the skip.
Three cases were added (`memo-two-forfeits`, `memo-forfeit-stale-draw`, and the five-pass
`memo-stale-gap`, which was designed so that a stale tile *rejects* a fragment the real depth test
accepts - the only direction in which a stale LRZ value can lose pixels). All of them pass on every
arm, including `out/diag-lrz-noslow`, the build that skips the write far more aggressively than the
memo - except that this build fails `clear-onetile`, i.e. exactly the case where it skips the *first*
write on a fresh image. `results/lrz-memo-gate.log` records the runs and the conclusion: a
skip-after-write is invisible in every shape tried, which is what Mesa's own LRZ documentation
predicts (a forfeit resets the direction and marks every fast-clear block "modified", so a load comes
from depth memory), and the acceptance test I first wrote - "the aggressive build must fail the
five-pass shape" - is not achievable, so it was the wrong test, not a proof that the memo is wrong.

What that leaves is a decision rather than an unknown: the memo's risk is bounded by the usage
whitelist (with sparse and alias exclusions), submit-time promotion, the A7XX gate and
`TU_DEBUG=no_lrz_memo`, and the one scenario the hardware does need the write for - the first write of
a fresh image - is the one it never skips. It stays unshipped in this pass because a product decision
has to be taken, not because anything failed.

The two cheap remaining findings in 0071 are recorded: the memo bit is written under
`device->submit_mutex` and read unsynchronised at record time (a legal two-command-buffer race), and
a second `VkImage` aliasing the same memory is outside what a usage whitelist can see. The first is
an atomic bool away from being moot; the second is a list of the mechanisms that can move bytes under
an image, to be stated in the patch header rather than modelled.

**Decided (2026-12-08): shipped in 27.0.0-devel-p69.** The product call was to ship the memo with
its risk written down rather than gate it, on these grounds: the full gate on the p68 line is clean
(21/21 battery, tile-resolve gate clean on both arms and both modes, ship suite byte-identical,
RP_CHECK hashes identical at RP_AREA=1/225/899), and the price re-measured against `out/p68` on the
same ABBA vehicle reproduces the effect: `gpu_ns` -20 469 ns, -2.9%, the only delta outside its own
run-to-run spread (section 7 of `results/lrz-memo-0071.log`). The residual risk is the one stated
above - a hidden consumer of per-tile LRZ values after a forfeit, which pixel tests cannot rule
out - and it carries the documented escape `TU_DEBUG=no_lrz_memo`.

## Recorded and not yet verified

These are the reports whose findings I have not walked in the tree. They are stored, complete, and
each is a lead rather than a conclusion:

- **formats/UBWC/mutable/sparse** (10): the largest cluster, and the one with the most plausible
  regressions because `fd6_ubwc_compat_mode()` now answers four different questions (create, import,
  copy-staging, fd6 image-view casts) and 0018 added a fourth consumer. The claimed regression - an
  NV12 plane-1 pair that staged before 0018 and now reinterprets across tile classes - **is now
  walked and closed as a measured negative** (`results/nv12-plane1-copy-probe.log`,
  `tests/a740-nv12-plane1-copy-probe.c`, in the battery since 2026-12-08): on gen2
  `layout[0].is_mutable` is false for every image, so 0018's `is_mutable` clause reduces to
  upstream's, and `R8G8`/`R16` are different UBWC compatibility types, so the pair stages on both
  arms - `TU_DEBUG=perf` shows staging on both, and 21/21 plane-0 and plane-1 copy rows are
  byte-exact on stock27, p69 and p70 with the validation layer quiet. The other nine findings of
  this cluster are still leads.
- **copy/blit/store hoists** (3): only candidate-only findings (0042's dual-plane hoist, already
  superseded by 0069's missing gate) plus two low ones; the shipped hoists were traced to their
  invariants by the reviewer and produced no finding.
- **render pass/autotune** (8): 0061's scope taken above; the rest are model statements about
  measured constants and the cross-command-buffer coupling that 0059/0060 make default. Perf-only,
  reversible (`TU_AUTOTUNE_FLAGS`), and the prose in those patch headers should be corrected where
  it claims a mechanism the code does not have.

## Decisions and open items

1. **0903 shipped into one artefact and was then withdrawn with the import it fixes** (see the status
   note in its section). The trade to keep in mind, if the import is ever rebuilt: those three checks
   remove ways for another process's numbers to become an address in our mapping, and no other change
   in this review touches a code path anyone outside this bench can run.
2. **0071 is a product decision, not an open defect.** The five-pass gate exists, every arm passes
   it, and the only build that fails anything fails the shape where the *first* write is skipped -
   which the memo never does. Either fold it into p68 on that evidence, or hold it; the price
   (19 635 ns of `gpu_ns` per frame, 2.8%) is already measured and does not change the answer.
3. **0061 - closed as a documented risk, not as a scoped change.** The MSM-only gate suggested here
   was built, measured against the hazard analysis, and dropped: it tests the ring count, which is
   not the variable, and it leaves kgsl unstated either way. The wait stays removed everywhere and
   the code says what it trusts (docs/wait-tile-end-hazard.md).
4. **0008/0013's confirmed holes needed probes, not patches first.** Done the same day:
   `tests/a740-clear-attach-route-probe.c` and `tests/a740-b2i-ccu-clean-probe.c`, both built by
   `scripts/build-test.sh`, both run against the ship line and stock. Nothing in the three findings
   needs a patch - 0008's two are a lost optimisation and an invariant violation, and 0013's third was
   this review's own probe recording a command the specification forbids. The remaining work is the
   measurement of the generic-clear route for dynamic passes (backlog 1 and 2) and 0008's narrowing
   arms (backlog 3).
5. **armada/0001** is a known defect of the image patches, not of a release; it is recorded here so
   that the image build is not rebuilt from a false premise.

## What this review cannot see

- Anything that requires executing Android: the published artefact has never been run, and no amount
  of reading substitutes for that.
- Preemption behaviour under a kernel other than this one: one A740, one msm version, one firmware.
- Per-tile LRZ contents. There is no instrument that reads the LRZ buffer here; the memo question is
  answered by pixel equivalence or not at all.
- Anything a future extension adds. This is why the two whitelists in this line (image usage for the
  memo, single-plane formats for the aimapper collapse) are whitelists: fail closed on the unknown.

Generated-by: LLM

## Addendum 2026-12-08: 0072, end-of-command-buffer CCU clean gated on a dirtiness memo

**Decided: shipped in p70.** Same standing as 0071 - the maintainer's rule is to ship the measured
change and write the risk down rather than gate it behind a proof this hardware cannot produce.

What it changes: `tu_EndCommandBuffer`'s unconditional `CCU_CLEAN_COLOR|CCU_CLEAN_DEPTH` pair now
emits only when `state.ccu_dirty` says something in that command buffer could have written through
the CCU. The flag is set by a pipeline bind (either bind point), a render pass begin (either
flavour) and `r3d_setup`, and is inherited by the primary at `vkCmdExecuteCommands`. Generic
clears deliberately do not set it (they invalidate, they do not dirty); r2d copies bypass the CCU.
Pending cleans lifted by `tu_clean_all_pending` still emit. `TU_DEBUG=no_eocb_clean` restores the
unconditional pair per command buffer inside one library, verified at the p69 level in the same
`.so`.

The risk, precisely: the safety of the gate is the completeness of that writer list. A path that
dirties a CCU line without a bind, a pass begin or `r3d_setup` would lose it across a context
switch - silently, and only for another GPU client. The list was made by mapping every writer of
`CCU_CLEAN_*`/`CCU_INVALIDATE_*` and every engine with a documented CCU write path in this tree;
the sites that raise their own real clean bits (`tu6_clear_lrz`, buffer-to-image finish) do not
depend on the gate. The gates (battery 22/22, RP_CHECK hashes identical at three render areas,
tile-resolve gate 12/12 in both forced modes, ship suite byte-identical) cover pass stores, LRZ,
blits, clears in every routing, copies, sparse and MSAA - what they cannot cover is a client
shape no probe here records, and that sentence is the risk.

Price: −303 ns per empty command buffer (N=128: −32 916 ns, −3.74%, arms non-overlapping; N=64:
−16 615 ns, −3.70%); the null arm - command buffers that render - is −104 ns, inside the floor,
inert by construction. `results/eocb-clean-0072.log`, `results/raw/mcb-eocb/`.

Generated-by: LLM
