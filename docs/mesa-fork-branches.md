# Branches for our patches on the Mesa fork

`rusmitkov/mesa` is public and SSH-reachable (`ssh -T git@ssh.gitlab.freedesktop.org`
answers `Welcome to GitLab, @rusmitkov!`). Its own `main` was `860402aa` (2026-12-08)
when this was written; the branches below are cut from upstream `main` `a2307d8`
(2026-12-13), which was fetched into the same clone.

Mesa's rules put the MR text and the submitter's judgement on the person, and
forbid autonomous activity on MRs; the branch is the handoff point and the
submitter opens the MR. One was opened on 2026-12-15: mesa!47454 for
`rm/tu-sparse-residency`. Danylo Piliaiev requested changes, Connor Abbott
commented, and the MR is superseded by mesa!47479 (Danil's own MR: same gate
lift, different answer for mutable sparse). See "The sparse residency review"
below; do not pursue !47454.

## Branches

| branch | commits | evidence | next |
|---|---|---|---|
| `rm/tu-sparse-unbind` | 2: `tu: do not report an address for a NULL buffer binding`, `tu: handle a NULL image binding without swapchain info` | A740 probe `rc=139 -> 0`, both with and without `VK_EXT_device_address_binding_report`; `dEQP-VK.sparse_resources.*` 6332 Pass / 0 Fail / 13070 NotSupported; `dEQP-VK.memory.binding.*` 6444 / 0 / 13294 | **local-only, not an MR**: both calls are invalid usage (`01030` + `memory-parameter` for buffers, `01045` + `01632` for images), and no real client passes a NULL binding; the guards stay in the release/Android stack |
| `rm/tu-sparse-residency` | 1: `tu: keep sparse residency self-consistent` | `dEQP-VK.sparse_resources.*` 2144 -> 6332 Pass, 0 Fail both arms; curated 953-case list unchanged; A740 probes byte-identical | **superseded**: mesa!47454 (changes requested) is replaced by mesa!47479. The gate lift stands; the layout change, the create refusal and the query refusal were rejected. The branch stays only as the record; the local stack's `0004`/`0051` were rewritten to the !47479 model on 2026-12-16 |
| `rm/nir-offset-wrap` | 1: `nir/lower_explicit_io: keep the 32-bit offset wrap with offset_shift` | A740 (Turnip, 2026-12-19, Mesa `7b0e7e5b942`): `a740-offset-wrap-probe` landed **0/64** wrapped stores on the 44-line and **64/64** with exact values and no stray writes on the patched build (`out/nir-offset-wrap-v1`, `git-18228c871e`, so sha `0a7654f6`); full probe battery matched the 44-line (format-list red byte-identical to recorded upstream). Original Adreno 840/LOF numbers are K11MCH1's report. | MR-ready candidate (device A/B + battery green, no competing MR found). This restores a de-facto wrapped-offset behaviour the driver had before `offset_shift`; by SPIR-V rules dropping the OOB store was allowed, so frame it as behaviour restoration, not a conformance fix. |
| `rm/tu-format-list-tiling` | 7: predicate move, uniform-swap tiling, NV12 UBWC-only, single-channel swap, no-list compat class, format-independence naming, base-as-list-member | A740 deterministic suite 94 EXACT / 0 MISMATCH (`results/test-0014-ship.log`); `a740-format-list-base` AGREES/EXACT on the branch vs `layout DIFFERS` + 1536/2048 words on upstream (`results/device-2026-12-17-format-list-base-*.log`); host gate table (`results/fmt-list-base-gate-table.log`); spec audit 2026-12-29 (`docs/analysis.md` 21.14) | No MR yet. The track's eight patches (these seven plus `rm/tu-ubwc-compat`'s `FD6_UBWC_B8G8R8A8_INT`) are imported into `armada/packages/armada-turnip` as `0029`-`0036`; the non-spec `TU_Z_MUTABLE` rule is retired there. The no-list tiled+UBWC win (+47 FPS, Mario) is not spec-reachable on A740; it returns only via application format lists (Eden #826). |

Pushed 2026-12-13; the sparse branches were rewritten on 2026-12-14 to trim
the commit messages and the authored code comments (functional code unchanged).
On 2026-12-15 the two unbind patches were rewritten again to drop the incorrect
"legal unbind" claim and the non-existent `01034`/`01054` VUIDs, and
`rm/tu-sparse-unbind` was deleted from the fork: those guards are local-only.
Also on 2026-12-15 the residency branch was squashed to one commit,
`d55972e54e8`: `0051` deletes the create-time check that `0004` adds, and a
series that adds a check and then removes it is not bisectable, so shipping the
pair as it was would have shown reviewers a 962-fail commit. The same pass cut
the commit body and the authored comments to what the code cannot say itself;
the tree is `e5d113d19e7`, the measured two-commit tree with comment text only
changed. Remote tips now: `rm/tu-sparse-residency` `c73b16f27b2` - the submitter
rebased `d55972e54e8` onto mesa main `4ba105a` on 2026-12-15, and that is what
mesa!47454 tracks - and `rm/nir-offset-wrap` `10fe026c998` (rebased onto
`7b0e7e5b942`, commit message updated with the 2026-12-19 A740 A/B;
rewritten again on 2026-12-20). The sparse
branches were force-pushed with `--force-with-lease` before any MR existed. The
first rewrite had already renamed the gate-lift subject: the change is common
code (it removes a condition, not a gen2 branch) and its subject now says so.
The first push needed a full-history clone first: GitLab rejects pushes from a
shallow repository (`shallow update not allowed`), so the depth-1 clone was
unshallowed before the branches went up.

## The sparse residency review (2026-12-15/16)

mesa!47454 was reviewed by Danylo Piliaiev (changes requested) and Connor
Abbott. Three of the four changes in the branch were rejected, and the reasons
are checkable in this tree:

1. **"Keep sparse images tiled" is unnecessary.** Danil: "The sparse works fine
   with linear fallback, the spec allows this". Connor: the sparse mip tail is
   emulated and "should always be at least as large as the hardware miptail and
   is bound as an opaque region". The arithmetic agrees:
   `fdl_get_sparse_block_size()` gives 128x128 texels for RGBA8 1-sample, while
   the linear fallback threshold is 16 texels, so every level fdl demotes to
   linear is already inside the mip tail, and the tail is bound with
   `VkSparseImageOpaqueMemoryBindInfo`. Tile mode never reaches sparse block
   addressing for those levels. The invariant is "tiled, or the whole image is
   the mip tail", not "one tile mode".
2. **The create-time refusal is not a legal `vkCreateImage` result.** Danil:
   "Not a valid return for vkCreateImage, should be either remove or turn into
   an assert". The spec lists neither `VK_ERROR_FEATURE_NOT_PRESENT` nor
   `VK_ERROR_FORMAT_NOT_SUPPORTED` for `vkCreateImage`, so `d55972e54e8`'s
   change of the code did not fix it.
3. **The query refusal breaks `dEQP-VK.api.*`.** Connor: `MUTABLE_FORMAT_BIT`
   without a format list means "can be compatible with everything", so the
   query may not refuse it; he tried the same thing when sparse residency was
   brought up and gave up. The blob is broken in the same place, which is what
   `dEQP-VK.sparse_resources.image_sparse_residency.mutable.*` exposes.

Consequence for the numbers: the 962 create failures that the patch calls the
middle state were produced by the create refusal added in the same branch, not
by a pre-existing layout bug. Without that refusal those 962 pass with the
linear fallback as well. The 2144 -> 6332 run stands as evidence for lifting the
gate; it is not evidence for the layout half.

What stands: the gate on `ubwc_all_formats_compatible` is wrong (mesa!47479
lifts it too), and the A740 run is the only A740 evidence in either MR.

mesa!47479 answers the mutable case the way the prop driver does: declare the
whole mutable sparse image a mip tail, report
`VK_SPARSE_IMAGE_FORMAT_NONSTANDARD_BLOCK_SIZE_BIT` with a huge
`imageGranularity` for linear images, and assert `tile_mode == TILE6_3 ||
mip_tail_first_lod == 0`. It pays for that with
`sparseResidencyStandard2DBlockShape = false` on gen1/gen2, so DXVK and
vkd3d-proton get no sparse there.

For the local stack, `0004`/`0051` were rewritten on 2026-12-16/17 to the
mesa!47479 model: the gate lift stays, the create and query refusals are gone,
a linear sparse image puts the whole image in the sparse mip tail, and the
format query matches the feature gate. The format-list patches that share those
helpers (`0005`, `0009`, `0010`, `0014`, `0050`, `0064`) were re-exported in the
same pass. The rewritten stack applies cleanly onto `adb5358d556` in both
release and sorted order to tree
`f28f4f669a50b436a7c9dd0826b21940417ddbef`; it was not built and no test was
run on it here.

The re-exported patch files carry the short Mesa message above a `---` fold and
keep the measurement prose below it. `scripts/apply-patch-stack.sh` stops at
the `---`, so a branch rebuilt from them gets the short message; `git apply`
ignores the prose. `0075`/`0077` were re-checked at `adb5358d556` and at
`a2307d8` on 2026-12-15 after the rewrite; the diffs still touch only comment
lines. The `0004`/`0051` pair exported on 2026-12-15 applied in order at
`a2307d8` to the then branch tree `e5d113d19e7`; the 2026-12-16 rewrite above
supersedes that export for the stack, and `rm/tu-sparse-residency` remains the
one-commit branch `c73b16f27b2` that mesa!47454 tracks. The patch files stay
split because the Android and release stacks apply them to a different base,
but a fork branch carries them as one commit: the pair is a
remove-and-replace of the same check, not two changes.

Update 2026-12-19: the local sparse copy left the release set entirely. `0051`
(the local port of mesa!47479) moved to `patches/waiting-for-mr/` - Danil's MR
carries the same answer upstream, and a duplicate would have to be re-resolved
at every rebase - and the `sparseResidencyImage2D` gate lift that was the first
half of the old `0004` left with it. `0004` keeps its number in the release as
the pure predicate move (`tu: move the mutable format-list predicates to
tu_formats`), which `0005`/`0010`/`0014`/`0064` build on; its `Relations:` and
the `Relations:` lines of `0009`/`0014`/`0050` were updated to match. The
release line is 42 commits above `8be58d950fd` (head `571db2b26dd`); all 42
exported files apply in sorted order to the tree the branch carries. Update
later the same day: the provisional-drop review restored `0011` and `0012`
(measured UBWC compat rows; see `docs/release.md` "The 44-patch line"), so the
ship line is now `tmp-audit-restore` at `363c68b596c`, 44 commits above the
same base, and `patches/RELEASE-STACK.txt` lists the 44 files. The stack
ships without the sparse change until mesa!47479 merges; then the upstream
version replaces the waiting file and the number is retired for good
(`patches/waiting-for-mr/README.md`). Update later the same day: the entire
fork moved onto `upstream/main` `7b0e7e5b942` (see the section at the end of
this file); the ship line is `tmp-audit-restore` at `997701e281f`. The three documented generic-clear failures
(`stale-lrz-tiles`, `clear-load-load`, `one-load-nodraw`, 49152 px each,
`results/audit-conformance-43-lrz-tile.log`) are the undefined unordered
shapes of the section above, not conformance failures. Per
`AGENTS.md` ("Probes and defences stay inside the Specification")
`tests/a740-lrz-tile-probe.c` now records a full ordering barrier between
consecutive passes, so every case has a defined result: the 42-patch line is
`PROBE-PASS: 0 expectation mismatch(es)`, 16/16
(`results/audit-conformance-42-lrz-tile.log`). The unordered-versus-barriered
comparison remains the hardening evidence in
`results/gc-{trigger,barrier}-*.log` for `rm/tu-generic-clear-a7xx`.

The four sparse patches are this repository's own (author `keks2293`), so they can
be submitted under Mesa's MIT license. They were exported against `adb5358d556` and
apply without fuzz onto `a2307d8`; that is what `git apply --check` reported for
each file on 2026-12-13.

## Device verification of the eight split branches (2026-12-17)

Each of the eight `rm/tu-*` branches plus `upstream/main` (`f44daa52b38`) as the
baseline was built in `localhost/mesa-build-fedora44-wsi-glslang` with
`MESA_GIT_SHA1_OVERRIDE`, the baked `git-<sha10>` identity was read back out of
every `.so`, and the artefacts were published under `out/<variant>/` (card) and
handed to the loader through `VK_DRIVER_FILES` - `/usr` untouched. Probes from
`tests/` (39 binaries via `scripts/build-test.sh`, plus `a740-unaligned-i2b-probe`
and `a740-secondary-dirty-probe` built by hand), one GPU workload at a time.
Full logs: `out/device-logs-2026-12-17/` (card); the ones cited below are
committed under `results/device-2026-12-17-*`. Compile verification: every one of
the 36 commits builds (`/tmp/opencode/sweep-summary.log`, 36/36 rc=0), so the
series is bisectable in the Mesa sense as well.

Per-branch gates, all green on the branch that owns the mechanism:
format-list-base (format-list-tiling), copy-mutable + image-copy-regions
(copy-image-ubwc), b2i-ccu-clean (ccu-clean), gmem-store-layers +
msaa-store-layers + cp-store-bench + secondary-dirty + image-clear-ranges
(clear-hoists), clear-attach-route + image-clear-ranges + depth-clear-mips
(generic-clear-a7xx), lrz-clear + depth-clear-mips (lrz), the five region probes
+ staged-copy-batch + unaligned-i2b + copy-mutable (copy-hoists), many-cb-bench
+ pipe-create (pipeline-draw-state).

Three results that are not branch regressions, each pinned down:

- **a740-format-list-base fails on upstream and passes on
  `rm/tu-format-list-tiling`** - the intended direction: upstream shows
  `layout DIFFERS` and 1536-of-2048 words differing for the base-omitted shape,
  the branch shows `AGREES`/`EXACT`. This is the 0064 gate confirmed on device
  (`results/device-2026-12-17-format-list-base-{upstream,branch}.log`).
- **a740-d32s8-attach-clear fails its under-synchronized family on the
  generic-clear branch exactly as its header documents** (a readback without the
  dependency the reader needs; the ship line loses the same family). The legal
  gate `D32_LEGAL_ONLY=1 D32_REPEATS=8` passes 9/9 variants
  (`results/device-2026-12-17-d32s8-legal-generic-clear-branch.log`).
- **a740-sec-inherit SIGSEGVs (`si_addr=0x30`) identically on upstream,
  clear-hoists and pipeline-draw-state** - the documented pre-existing
  `pInheritanceInfo=NULL` read behind an `NDEBUG`-removed assert
  (`results/device-2026-12-17-sec-inherit-upstream.log`). Not created and not
  fixed by any branch.  Correction (2026-12-27): NULL `pInheritanceInfo` on a
  secondary is invalid usage (`VUID-vkBeginCommandBuffer-commandBuffer-00051`),
  so the guard branch `rm/tu-sec-inherit-null` was deleted in the
  fiction/overhead cleanup, not kept; record in `patches/dropped/README.md`.

**a740-lrz-tile is the device evidence for the generic-clear MR.** Its three
documented regression-gate cases (`stale-lrz-tiles`, `clear-load-load`,
`one-load-nodraw`; see the probe header, 2026-12-06) fail identically -
`color_bad=49152/1048576`, deterministic - on `upstream/main`, on
`rm/tu-lrz`, and with `TU_DEBUG=no_lrz_memo` off the memo, because upstream
enables `has_generic_clear` for a7xx without a per-pass load gate and a pass
that fast-clears colour while loading depth loses the bottom rows. On
`rm/tu-generic-clear-a7xx`, whose third commit is exactly that per-pass gate,
the probe is `PROBE-PASS: 0 expectation mismatch(es)` (16/16):
`results/device-2026-12-17-lrz-tile-{upstream,lrz-branch,lrz-branch-knoboff,generic-clear-branch}.log`.
Suggested line for the MR description (the user posts it): *on a7xx a render
pass that fast-clears a colour attachment while another attachment is loaded
loses the bottom rows of the cleared colour attachment - depth is unaffected;
the `a740-lrz-tile-probe` cases `stale-lrz-tiles`, `clear-load-load` and
`one-load-nodraw` fail on current main, 49152 of 1048576 pixels, deterministic,
and pass with this series (16/16, Adreno 740, 2026-12-17).*

## Isolating the generic-clear bottom-rows bug (2026-12-17)

The per-pass gate changes two things at once for a pass that loads an
attachment: its load-op clears move off the generic path, and
`tu_render_pass_cond_config` starts running instead of returning early on the
device flag. `results/lrz-stale-clear-probe.log` pinned the bug to the device
flag by bisect and by reverting stack commits, but never separated those two.

`diag-gc-x` (local branch `de36c6a9b6`, `upstream/main` `f44daa52b38` plus the
four in-pass emission sites gated on `pass->generic_clear` and nothing else -
`tu_render_pass_cond_config` keeps upstream's device-wide early return) was
built in the same container and run through `tests/a740-lrz-tile-probe.c`
against the same device in one session:

| build | cond analysis on load passes | load-pass clear | the three cases |
|---|---|---|---|
| `upstream/main` `f44daa52b38` | skipped (device flag) | generic | FAIL, 49152 each |
| `diag-gc-x` `de36c6a9b6` | skipped (device flag) | cp_blit | PASS 16/16 |
| `rm/tu-generic-clear-a7xx` `cfb6c34d413` | runs | cp_blit | PASS 16/16 |

X passes with the conditional load/store analysis still skipped, so the skip
is not the mechanism - the generic-clear emission is. Gating the emission
sites is what fixes the bug; the branch's `tu_render_pass_cond_config` change
is the consistency companion to gating the `vkCmdClearAttachments` route (a
load pass that then takes the draw route contributes bin geometry and needs
the analysis), not what these three cases measure. This also re-confirms the
2026-12-06 attribution on current upstream, where `7a43431e65f` (2026-12-03)
enabled `has_generic_clear` on all A7XX - Danylo tested that on A740 with CTS
and games, neither of which draws little or nothing over the band the clear
loses.

Logs `results/device-2026-12-17-xcheck-{upstream,diag-gc-x,generic-clear-branch}-lrz-tile.log`;
build identity `git-de36c6a9b6`, published under `out/diag-gc-x/`.

## Extent sweep: where the bottom-rows bug starts (2026-12-18)

`tests/a740-gc-extent-sweep-probe.c` repeats the `one-load-nodraw` shape
(colour CLEAR + depth LOAD + zero draws, full renderArea) at 8..512 px beside
the 1024 px case, on `upstream` and on the gate branch:

| extent | upstream `main` | `rm/tu-generic-clear-a7xx` |
|---|---|---|
| 8x8 | PASS | PASS |
| 16x16, 32x32, 64x64 | FAIL, every pixel bad | PASS |
| 128x128 | FAIL, every pixel bad | PASS |
| 256x256, 512x512, 1024x1024 | FAIL, exactly 49152 px bad | PASS |

`two-clear-nodraw` (second pass depth CLEAR instead of LOAD) passes at 1024 px
on upstream too - the trigger needs the depth LOAD in the same pass, which is
what the per-pass gate removes. The lost count is constant at 49152 px from
256 px up, so the corrupted band is a fixed-size region, not a fraction of the
extent; the per-extent first-mismatch coordinates are in
`results/gc-extent-sweep-upstream.log`.

The threshold matters for CTS coverage: the existing zero-draw cases are
`renderpasses.renderpass1/2.no_draws.no_draw_clear_load_store` (1x1 image,
colour-only, single-pixel check - `vktRenderPassTests.cpp:6128`) and
`renderpasses.clear_some_attachments` (8x8 image) - both below the 16 px
threshold, so no existing CTS case can observe this bug at any correctness
level. A regression case needs an extent of at least 16 px.

## Mirror shapes (colour LOAD + zero draws) are not affected (2026-12-18)

`tests/a740-gc-mirror-probe.c` extends the probe's rp struct with the colour
load op and measures the mirror zero-draw shapes the translation-layer
viewmodel/HUD/decal passes produce: colour LOAD + depth CLEAR and colour LOAD
+ depth LOAD, no draws in the second pass, at 1024 and 64 px. Result: all four
PASS on `upstream/main` as well as on the gate branch (which passes 20/20);
upstream's three known failures are the usual colour-CLEAR cases. The bug is
asymmetric - it needs the pass's own colour fast clear emitted on the generic
path together with a depth LOAD; a colour LOAD pass emits no generic clear and
loses nothing. The gate remains symmetric by construction, but no measured
shape on the LOAD side needs it.

Logs `results/gc-mirror-{upstream,mr}.log`.

## Generic-clear trigger: a previous draw is required (2026-12-18)

`tests/a740-gc-mirror-probe.c` grew three shapes that separate the failing
`one-load-nodraw` from its near misses, all measured on `upstream/main`
`f44daa52b38` and on the gate builds in one session:

| shape | passes 1 | pass 2 | upstream | gate / MR |
|---|---|---|---|---|
| `preclear-distinct` | colour CLEAR `0xFF4080C0`, depth CLEAR 1.0, no draw | colour CLEAR black, depth LOAD, no draw | PASS | PASS |
| `preclear-nonfc` | colour CLEAR `0xFF4080C0`, depth CLEAR 0.5, no draw | colour CLEAR black, depth LOAD, no draw | PASS | PASS |
| `single-dload` | none; both attachments defined by image clears | one pass: colour CLEAR black, depth LOAD, no draw | PASS | PASS |
| `one-load-nodraw` | colour CLEAR `0xFF4080C0`, draw z=0.5 | colour CLEAR black, depth LOAD, no draw | FAIL 49152 px | PASS |
| `one-load-nodraw-depth-barrier` | as `one-load-nodraw` | same, plus a depth barrier `LATE_FRAGMENT_TESTS -> EARLY_FRAGMENT_TESTS`, depth write -> read+write | PASS | PASS |
| `one-load-nodraw-exec-barrier` | as `one-load-nodraw` | same, plus the barrier with both access masks 0 (execution ordering only) | PASS | PASS |

A first pass that only clears - even a non-fast-clear 0.5 depth clear that
writes the depth memory - is not enough.  A single pass with no previous render
pass at all is not enough.  The failing shape needs the first pass to *draw*:
fragments, not just clear values, are what makes the second pass's generic
colour clear lose its bottom band.  That points at state a draw establishes
(LRZ memory/direction, GMEM residency, or the autotuner's view of the pass)
rather than at the depth value itself.

The failing pixels are not garbage: they hold `0xFF4080C0`, the *first* pass's
clear colour (the same is true of `stale-lrz-tiles` and `clear-load-load`,
whose bad pixels hold that case's earlier colour).  And any inter-pass barrier
- even one with both access masks 0, which establishes no memory dependency at
all - makes the failure disappear on unpatched upstream.  Both facts point at
the same mechanism: without an ordering dependency between the two passes, the
driver lets the first pass's tile traffic overlap the second pass's generic
colour clear, and the bottom band ends up keeping the first pass's content
instead of the clear value.  The barrier forces the first pass to finish
first, so the overlap never happens.

## The unordered shape is outside the Specification (2026-12-18)

That mechanism decides the status of the whole quirk.  The Vulkan Specification
(chapter "Render Passes", note `renderpass-multipassorderingnote`) says:

> There is no implicit ordering between separate render passes, even in the
> same command buffer, and even when the attachments match. [...]
> New applications should avoid relying on this ordering until an appropriate
> barrier is added to the API. [...]
> Implementations where applications are performing this splitting are
> encouraged to continue supporting this guarantee [...]

(The implicit subpass dependency the spec does define, from
`VK_SUBPASS_EXTERNAL` into the first subpass, only exists when there is an
automatic layout transition away from `initialLayout`, and it releases nothing:
`srcAccessMask` is 0.)

So `one-load-nodraw` as recorded - two passes, no barrier - has no defined
result, and upstream's stale band there is not a conformance violation.  With
the canonical depth barrier the shape is fully defined, and upstream passes it:
there is no spec-defined failing shape, therefore no valid VK-GL-CTS regression
case for this quirk can exist.  The per-pass gate in `rm/tu-generic-clear-a7xx`
is hardening in the unspecified region - it restores the de-facto ordering
guarantee the note asks implementations to keep providing, which real apps that
chain passes without barriers do rely on - and the MR description must say so
instead of claiming a conformance fix.

Logs `results/gc-trigger-{upstream,rm,diag-gc-x,rebased}.log` and
`results/gc-barrier-{upstream,rm,diag-gc-x,rebased}.log` (the latter with the
two barrier cases; upstream fails only the three unordered shapes).

## Release stack rebased onto 8be58d950fd (2026-12-18)

The 54-patch release stack was rebased from `adb5358d556` onto upstream
`8be58d950fd`, which carries `7a43431e65f` (generic clear on all A7XX).  The
rebased series is `stack-rebase-final` at `6f4ada84d9a` (54 commits, tree
`282d28955f9`), pushed as `rm/release-stack-8be58d950fd`.  The only conflict
was `0019`: upstream's `tu_flush_for_access` now takes a `struct tu_device *`,
so the `tu_clear_blit.cc` call became
`tu_flush_for_access<CHIP>(cmd->device, &cmd->state.renderpass_cache, ...)`.

A clean patch-files-only application in `/tmp/opencode/verify-rebase`
(`58595f2b93d`) produces the same tree `282d28955f9`; the diff against
`8be58d950fd` is 27 files, 3674 insertions, 673 deletions.  The verification
build is `out/stack-rebase-8be58d950fd/libvulkan_freedreno.so`
(sha256 `b914de76...`, identity `Mesa 27.0.0-devel (git-58595f2b93)`).

Device gates on that build:

- `a740-lrz-tile-probe` 16/16, `a740-gc-extent-sweep-probe` 23/23,
  `a740-gc-mirror-probe` 26/26 (including the three new trigger shapes);
- `a740-tile-resolve-probe` PASS (144000000 px, 0 mismatches);
- `scripts/probe-battery.sh` available subset: 21 of 28 pass, 5 probes are not
  built in `/tmp/opencode/probe-bin`.  The one failure was
  `a740-sparse-layout-gate-probe`: the `RGBA8_linear_tiling` case expects
  `vkCreateImage` to refuse sparse residency with linear tiling, and the
  rebased build returned SUCCESS.  Upstream and the MR branches cannot even
  create the device for this probe (`VK_ERROR_FEATURE_NOT_PRESENT`, the stock
  `sparseResidencyImage2D=0`), so there is no baseline to compare against.
  Resolved in the next section - the probe's expectation was the wrong half -
  before the stack was called clean.

Logs `results/rebase-8be58d950fd-{build,device,battery}.log`.

## The sparse mismatch: the probe's expectation was wrong, not the driver (2026-12-18)

The `RGBA8_linear_tiling` EXPECT-MISMATCH(create) was first "fixed" by adding
a create refusal back (`VK_ERROR_FEATURE_NOT_PRESENT` for
sparse+LINEAR, amended 0051 `3a1f3bbab73`, built as `out/stack-rebase-v2`).
That was wrong and was reverted the same day: `AGENTS.md` and the
mesa!47454 review above already answer this.  Danil: a create refusal "is not
a valid return for vkCreateImage, should be either remove or turn into an
assert" - the spec lists neither `VK_ERROR_FEATURE_NOT_PRESENT` nor
`VK_ERROR_FORMAT_NOT_SUPPORTED` - and the adopted mesa!47479 model is that a
linear sparse image works: whole image in the sparse mip tail, non-standard
block size.  The rewritten 0051 already implemented exactly that; the probe
was still expecting the old refuse behaviour.

The correct resolution, now in place:

- **Query** keeps refusing sparse+LINEAR (`VK_FORMAT_NOT_SUPPORTED`, a legal
  result there, and right per `VUID-VkImageCreateInfo-tiling-04121`: the
  combination is invalid application usage).
- **Create** does not refuse: a create that arrives anyway succeeds, with the
  whole image in the mip tail (`fd6_layout.c` puts all of a linear sparse
  image there; `tu_fill_sparse_image_memory_reqs()` reports the
  non-standard block shape).  0051's code is unchanged from the first rebase;
  only its commit message records the VUID-04121 story.
- **Probe** `RGBA8_linear_tiling` now expects query-refuse + create-SUCCESS;
  its header describes the mip-tail model instead of the rejected keep-tiled
  approach.

Final state: 0051 re-amended message-only (`ac64930e572`), stack
`stack-rebase-final` = `36108457912`, tree `282d28955f9` - the same tree as
the first rebase, so the stack code never carried the refusal into any
measurement.  Patch files re-exported, patch-only application re-verified
(tree match).  Rebuilt as `out/stack-rebase-v3` (sha256 `65733fde81e22438`,
identity `Mesa 27.0.0-devel (git-3610845791)`): `a740-sparse-layout-gate-probe`
11/11 (linear case: query FMT_NOT_SUPPORTED, create SUCCESS, imgreq 65536,
functional bind/fill/readback EXACT), `a740-sparse-unbind-probe` pass,
battery 22 of 28 with zero failures, mirror 0 mismatches, extent sweep 23/23.
Logs `results/sparse-fix-{gate,unbind,battery}.log`.

Lesson recorded per AGENTS.md ("reuse the repo before improvising"): the
answer to the mismatch was already written in this repo's own review section;
the refusal detour came from reasoning at the spec without checking the
maintainers' model first.

## MR rm/tu-generic-clear-a7xx reworked onto 8be58d950fd (2026-12-18)

The MR was reworked from three commits on `f44daa52b38` to four on
`8be58d950fd` (HEAD `dad813215be`, force-pushed):

- `5d3f951b5eb` / `f900ad60bf7` - the two hoists, unchanged except for the
  rebase;
- `a9c5000cef9` "tu: restrict generic clear to passes without attachment
  loads" - message rewritten to the honest framing: the Specification gives no
  implicit ordering between separate render passes
  (`renderpass-multipassorderingnote`), so barrier-less chains have no defined
  result and there is no conformance failure to point at; the change restores
  ordering behaviour for passes that load attachments and keeps the fast path
  for all-clear passes.  It cites the measurement (49152 px at 1024x1024
  before, none after; barriered variants pass either way);
- `dad813215be` "freedreno: enable QCTDD12766770 on a7xx gen2" - the quirk
  was split out of the restriction commit into its own commit (it is an
  unrelated r8g8 fast-clear alignment fault guard, matching gen3 and the
  local A740 line), with the rebase conflict in `freedreno_devices.py`
  resolved against upstream's new `has_mad32_bf16` line.

Device gates on the rebuilt branch (`out/rm_tu-generic-clear-a7xx-rebased`,
identity `git-dad813215b`): `a740-gc-mirror-probe` PASS 0 mismatches,
`a740-gc-extent-sweep-probe` 23/23 PASS, `a740-lrz-tile-probe`,
`a740-clear-attach-route-probe` 64/64, `a740-depth-clear-mips-probe`,
`a740-image-clear-ranges-probe`, `a740-lrz-clear-probe`,
`a740-b2i-ccu-clean-probe`, `a740-dyn-tiling-memo-probe` all PASS, and
`a740-d32s8-attach-clear-probe` PASS with `D32_LEGAL_ONLY=1` (the battery's
own setting; the unordered shapes it also carries fail on this branch and on
the whole release stack - they are the barrier-less load shapes the spec does
not define, and only upstream passes them because upstream keeps generic
clear off).

The two remaining probe failures were run down and are not MR regressions:
`a740-format-list-base-probe` fails identically on plain upstream
(`f44daa52b38`) and only passes with the release stack's format-list patches;
`a740-d32s8-attach-clear-probe`'s DS-load family is the same unordered-shape
story as above (fails on old and new MR builds and on the stack, passes on
upstream, deterministic over 3 repeats each).

## The CTS contribution is dropped (2026-12-18)

The dEQP case drafted for `vktRenderPassTests.cpp`
(`/tmp/opencode/cts-patch/`, +509 lines) is abandoned: the trigger shape
(needs an unordered barrier-less pass chain) has no defined result in the
Specification, so no valid CTS regression case exists for this bug - a case
built from the trigger would be testing undefined behaviour, and any CTS case
with the canonical barriers upstream inserts would pass with or without the
fix.  The uncommitted change in `/var/home/armada/opencode/cts` was reverted
(`git checkout` of `vktRenderPassTests.cpp`; the untracked `build/` directory
is left alone).  The draft files stay in `/tmp/opencode/cts-patch/` as the
record of what was dropped and why.

## Is QCTDD12766770 needed on Adreno 740? The experiment (2026-12-18)

The quirk (upstream: a7xx gen3 only) routes every R8G8 `vkCmdClearColorImage`
to cp_blit instead of the generic clear, because of a Qualcomm TDD fault:
"Clearing VK_FORMAT_R8G8_* with fast-clear value, certain dimensions (e.g.
960x540), and having GMEM renderpass afterwards".  Our device is a7xx gen2,
the fault was never reproduced here, and its full faulty dimension set is
unknown.  The A/B experiment, driven by a new probe
`tests/a740-r8g8-fastclear-stress.c`:

- Per case: clear a whole R8G8 image (UNORM/SNORM/UINT/SINT) with a uniform
  colour, then a GMEM renderpass over the same image (LOAD + scissored
  fullscreen draw + STORE), then copy-to-host and readback.  Grid: 12 extents
  around 960x540 (+-8 texels, plus ordinary sizes) x 4 formats x 4 colours x
  `RS_ITERS=8` = 1536 iterations per build.
- Three builds off the same `8be58d950fd`: `out/quirk-off` (no quirk on gen2
  - R8G8 image clears go through the generic clear), `out/quirk-on`
  (`+ QCTDD12766770 = True` on gen2, commit `49c2fc97ad3` - clears go to
  cp_blit), and the release stack `out/stack-rebase-v3` (patch 0008 carries
  the same pair).
- Result: all three PASS, 1536/1536 iterations, zero readback mismatches, and
  `dmesg` shows no new `gpu fault`, hang or reset around any run
  (`results/quirk-ab-summary.log`, `results/stress-*.log`).

Verdict: evidence of absence for the swept shapes, not proof the quirk is
unnecessary - the TDD comment says "e.g. 960x540", so the faulty set is
broader than this grid.

Outcome: the quirk commit was dropped from the MR anyway (user's call,
2026-12-18): shipping a guard for a fault nobody here can reproduce, whose
only effect on passing workloads is a few extra cp_blits, was not worth the
review noise.  The branch `rm/tu-generic-clear-a7xx` is now the 3
generic-clear commits ending at `a9c5000cef9`, force-pushed after a rebuild
(`out/mr-no-quirk`) and a device smoke (mirror probe PASS, 0 mismatches).
The question stays recorded here with its A/B logs, so if a fault is ever
seen on a real workload the answer - and the exact one-line change
(`49c2fc97ad3`) - is one commit away.

Probe-semantics notes that cost a debug cycle (kept in the probe's comments):
`VkClearColorValue` array elements map to R,G,B,A and the member must match
the format's numeric type (normalised floats for UNORM/SNORM, integer
members for UINT/SINT); and the marker-draw expectation is per-format -
SNORM clamps 1.0 to 0x7f, and float-to-int packing is not predictable, so
the marker rectangle is not byte-checked for the integer formats.

## The cheaper alternative was tested and does not work: WFI before the clear (2026-12-18)

Before defending the MR's cost (generic clear off in passes with attachment
loads), the cheap alternative got a fair test: keep the generic clear
everywhere and emit a WFI (`tu_cs_emit_wfi`, i.e. CP wait-for-idle) before
`tu7_emit_subpass_clear()` whenever the pass loads an attachment.  Test
branch `rm/gc-wfi-test` (`/tmp/opencode/wfi-var`, build
`out/gc-wfi-variant`, identity `git-7a3db2abd4`), built off the rebased MR.

Result: the WFI does NOT fix the loss.  The mirror probe fails the same
three shapes with the same 49152 lost pixels and the same `col@512` split as
the unpatched base.  A full CP-idle wait before the clear does not order
whatever overlaps with it - so the racing actor is not simply "previous pass
commands the CP has not finished", and no obvious in-stream barrier fixes it.
That kills the "just insert a cheap barrier instead" review objection with a
measurement instead of an argument, and it means the mechanism is NOT settled:
the loss reproduces identically with and without the WFI, so what overlaps
with the generic clear's tile traffic is still unexplained.  The MR's claim
stays at the behavioural level (barrier-less chains lose pixels; restricting
the generic clear restores them), not a microarchitectural one.

Cost of the restriction, measured with `tests/a740-mixedpass-bench.c`
(1024x1024 B8G8R8A8 + D32S8, zero draws, one pass per iteration, 20 warmup +
200 timed, GPU timestamp ns and CPU submit+wait ns; `results/mixedpass-bench.log`):
on this zero-draw shape the clear route is below the bench's noise - all
three builds sit at ~2.3us GPU median per pass with a bimodal ~2/6us spread
(timestamp quantisation plus clocks), and the CPU medians (~60-64us) are
submit+wait dominated.  Honest reading: the fallback costs nothing visible
at this shape, but this bench cannot resolve sub-microsecond clear-route
differences, so it is a smoke number, not a precise cost.  The realistic
client check is vkmark (rebuilt in the container; the old binary was in
/tmp and got cleaned).

## The mechanism, found: dirty CCU lines, not CP ordering (2026-12-18)

The WFI result pointed at caches, and the follow-up confirmed it.  The
upstream image-clear path already guards its generic clear with
`TU_CMD_FLAG_CCU_INVALIDATE_COLOR | TU_CMD_FLAG_WAIT_FOR_IDLE` ("Generic
clear doesn't go through CCU"); the renderpass load-op clears had no such
guard.  Test branch `rm/gc-ccu-test` (`/tmp/opencode/ccu-var`, build
`out/gc-ccu-variant`, identity `git-c95a6aa03a7`): before the generic clear
in a pass that loads an attachment, set the same flush bits the image-clear
path uses and emit the cache flush.  Result: **mirror probe PROBE-PASS, 0
mismatches** - the loss is gone.

So the story is: the previous pass leaves dirty lines in the CCU; the
generic clear writes sysmem around them; the later resolve writes the stale
lines back over the cleared band (the `col@512` split is the tile/column
granularity of that writeback).  A WFI orders commands but does not touch
the CCU, which is why it changes nothing; an application barrier works
because in Tu it triggers exactly these CCU invalidations.

Cost of the CCU variant, same 4-way bench rerun in one session
(`results/mixedpass-bench-4way.log`): mixed-pass GPU median 2447ns vs
2343-2395ns for the other three builds - one timestamp quantum, within this
bench's noise.  The MR nonetheless stays on the restriction: the CCU
invalidate is a whole-cache hammer on every mixed pass whose real-workload
cost is unmeasured (vkmark-style clients don't run barrier-less mixed
passes), while the restriction only demotes the undefined-behaviour shape,
is simpler, and needs no cache-coherency guessing on a7xx.  The CCU finding
is the answer to "why not just flush the caches instead" - it was tested,
it works synthetically, and it is a bigger hammer than the problem needs.

## What Mesa asks for

From [Submitting Patches](https://docs.mesa3d.org/submittingpatches.html):

- **One merge request per logical change.** Commits inside it must each build and
  be bisectable; a commit should touch one Mesa component where possible and never
  mix formatting with behaviour. No fixup commits in a pushed series.
- **Rebase, do not merge.** `git rebase -i origin/main`; the branch stays a clean
  series.
- **Personal fork, never `main`.** MRs come from the fork; pushing to `main` is
  forbidden, and the merge is done by assigning the MR to `@marge-bot`.
- **Title and commit prefix** name the module (`freedreno:`, `nir:`, `tu:`), first
  line <= 75 columns, body says why. `Fixes:` for a regression, `Closes:` for an
  issue.
- **Testing** per commit: the tree builds, `meson test`, and where possible
  dEQP/Vulkan CTS or a device run. An MR without test evidence is a draft.
- **AI disclosure.** `Assisted-by: LLM` when AI took part in decisions or code,
  `Generated-by: LLM` when it wrote almost everything. The submitter must
  understand the change, write the MR text in their own words, and interact with
  reviewers directly; autonomous MR activity is explicitly not allowed.
- **License.** Mesa takes contributions under MIT. Code from GPL-3.0 projects
  cannot be sent as-is; it has to come from its authors or be an independent
  implementation.

## License gate, now checked against each source

| source | license | what that means here |
|---|---|---|
| this repository's patches | no license file; author `keks2293` | the author can submit them under MIT |
| `The412Banner/Banners-Turnip` | GPL-3.0 | nothing from it can be sent to Mesa as-is |
| `Droid-Deck/Drivers` | GPL-3.0 | its NIR/IR3 patches cannot be sent as-is |
| `WinNative-Emu/Drivers` | GPL-3.0 | Max's mesh-shader, wave32 and A8xx hang series cannot be sent as-is |
| `Vauzi-17/710` | GPL-3.0 | the A710/A720 entries cannot be sent as-is |
| whitebelyash's `turnip/gen8` commits | Mesa-fork lineage (MIT), distributed inside a GPL-3.0 repo | the code's own license is compatible, but the authors should be asked before someone else submits their series |

So the branches that reach an A740 through Banners' recipes are not upstream
candidates; only the sparse fixes above and the NIR wrap are ours.

## Topic branches still to build

| branch | contents | blocker |
|---|---|---|
| `rm/freedreno-a8xx-gen8` | the 11-commit gen8 stack, then A825/A850 entries, shared-mem and double-threadsize follow-ups | GPL-3.0 distribution / authorship; also carries `HACK:` commits that are not upstream material |
| `rm/freedreno-winnative` | mesh-shader emulation, wave32 subgroups, three A8xx hang fixes, DD shuffle broadcast | GPL-3.0 |
| `rm/freedreno-a710-720` | A710/A720/A722 device entries and the UBWC gralloc detection | GPL-3.0; coordinate with Vauzi-17 |
| `rm/android-ndk-build-fixes` | `0902`, Bionic stub and NDK r29 cross-build fix (two commits: `buffer_handle_t` type, meson warning flag; and `0904` = `rm/nir-offset-wrap` in the Android AIO stack) | Android-only, out of Mesa's scope. The 0902 part came off the repo's stacks on 2026-12-27 - a no-op for the distro-clang toolchain, record: `patches/dropped/README.md` - the branch is kept as history only. 0904 lives on as the Linux-side `rm/nir-offset-wrap` branch (same hunk), the first item of the MR queue. |

Dependency order inside the A8xx work: `0001 -> 0002`, then `0003`, `0004`, `0005`,
and the shuffle fix after `0002` (`make_shuffle_mixed` builds on the half-subgroup
change). The gen8 commits keep their own order; A825/A850/shared-mem/double-threadsize
go after them because they edit the same device table.

## Build branches

The Android legs are recipes, not review units. When the build tree exists, cut one
branch per leg from the same base and record the tree hash next to the artefact:

| branch | base | contents |
|---|---|---|
| `rm/android-standard` | `cad5ef5` | `0902` only |
| `rm/android-a8xx` | `cad5ef5` | `0902` + winnative + gen8 |
| `rm/android-710-720` | `cad5ef5` | `0902` + A710/A720 |
| `rm/android-aio` | `cad5ef5` | `0902` + winnative + gen8 + A710/A720 + D32S8 |

They are never opened as MRs.

## Commands

```sh
git clone git@ssh.gitlab.freedesktop.org:rusmitkov/mesa.git
cd mesa
git remote add upstream https://gitlab.freedesktop.org/mesa/mesa.git
git fetch upstream

git switch -c rm/topic upstream/main
# ... commits ...
git push -u origin rm/topic
```

Keep the fork in sync before cutting a branch: `git fetch upstream && git switch main &&
git merge --ff-only upstream/main && git push origin main`.

For an MR: title prefixed with the module, target `main` for a topic branch, target
the dependency branch for a stacked series and say so in the description, and tick
*Allow commits from members who can merge to the target branch*. Draft it until the
device run exists.

## 2026-12-19 patch audit and MR !47617 rework

### Release line and candidate set

Every patch in the release and candidate sets was re-checked against the audit rule
(re-check all; if a question remains, remove it from the stack and move the file to
`patches/dropped/`).  Result:

- Release set: 54 -> 47 files in `patches/RELEASE-STACK.txt`; dropped 0011, 0012, 0015,
  0016, 0017, 0023 and 0061.
- Candidate set: 18 -> 9 files, kept 0030, 0033, 0039, 0047, 0069, 0076, 0078, 0079 and
  0088; dropped 0034, 0038, 0040, 0042, 0045, 0046, 0052, 0065 and 0070.
- The 16 retired files were moved with `git mv` to `patches/dropped/` and kept verbatim
  as records; each reason is in `patches/dropped/README.md`.  They are in no recipe or
  bundle.  `scripts/patch-index.py` now knows `patches/dropped/` (it does not lint the
  archived patch headers and reports links to retired numbers as documented gaps);
  `scripts/dump-patch-stack.py`'s commit map was reduced to the 47 kept commits.

The reduced series is `tmp-audit-drop` at `01bf71c99ae` (47 commits on `8be58d950fd`,
tree `cdeff05b50e`); the older `stack-rebase-final` (`36108457912`, 54 commits) stays
as history.  All 47 kept patch files were re-exported from `tmp-audit-drop` with their
prose headers preserved.  Applying `patches/RELEASE-STACK.txt` in order with plain
`git apply` onto a clean `8be58d950fd` gives `applied=47 fail=0` and the resulting tree
matches `tmp-audit-drop` (`TREE MATCH`).  The reduced line was built as
`out/tmp-audit-drop/libvulkan_freedreno.so` (sha256
`981846c3bf54e9537b49cd42ecfcc491bfadbce2da86b28aa53dab784a034694`, identity
`Mesa 27.0.0-devel (git-01bf71c99a)`, build rc=0).

Stale headers in kept patches were cleaned in the same pass: 0018 now says it is in
the release set and that its rewritten ladder subsumes the retired 0016/0017; 0019-0026
no longer describe themselves as unreleased p14 candidates; 0013 was reworded per the
2026-12-07 safety review - its guaranteed-barrier shapes pass on stock too, so it is
robustness against a missing barrier plus the packet-count win, not a guaranteed-case
fix; 0006/0024/0068/0069 no longer present retired files as live dependencies.

### MR !47617 (`rm/tu-generic-clear-a7xx`)

The MR branch `rm/tu-generic-clear-a7xx` is now `24a954800a5` on
`5595ee94083` (upstream main), carrying only the two result-invariant hoist commits
(the generic-clear gate commit was removed from the MR; its tip is archived at tag
`archive/gc-pass-gate` = `c690a98f380`).  The MR is perf-only with its marginal measured
win and the disclosed `buffer_id` reallocation in hoist 1; the MR title and description
still describe only the first commit and are the owner's to update.
`out/mr-hoists-only` built rc=0.  Update the same day: the ship line's copies of the two
hoists (release 0025/0026) were comment-synced to the MR text (fixup + autosquash, code
tokens identical, only the `__LINE__` immediates of `vk_errorf` call sites below shift by
-2), so fork and MR now carry the same words; the line was rebuilt as
`out/audit-conformance-44` (identity `git-363c68b596`).  The MR itself was re-cut on the
owner's instruction after !47617's close: branch `rm/tu-generic-clear-hoists` on the then
-current `upstream/main` `46414519dbf` (upstream had not touched `tu_clear_blit.cc` since
the old base, so the cherry-picks are clean and the changed-line set is identical to the
old branch), commit messages rewritten with the VK pseudocode and Specification quotes,
built as `out/mr-gc-hoists-v2` (identity `git-4ccb9d8c8f`, rc=0) with
`a740-clear-attach-route-probe` 64/64 and the clearval probe PASS on it.

### `0008` generic-clear gate completed spec-conformantly

The gate folded into release `0008` was completed on 2026-12-19 so every generic-clear
decision the render pass owns reads `pass->generic_clear`:

- `tu_emit_blit()` store path (`BLIT_EVENT_STORE_AND_CLEAR`) now checks
  `cmd->state.pass->generic_clear` instead of the device-wide
  `use_generic_clear_for_image_clear()`.
- `tu_setup_dynamic_inheritance()` sets `pass->generic_clear = false` explicitly:
  a dynamic-rendering-inheritance secondary has no load ops in its
  `VkCommandBufferInheritanceRenderingInfo` and may be executed in any compatible
  primary pass, so it keeps the legacy clear path.  Both paths implement the same
  Vulkan clear semantics; the gate only chooses the hardware path.
- `tu_render_pass_cond_config()`'s comment now describes the complete gate coverage;
  clears outside a render pass (`vkCmdClearColorImage` / `vkCmdClearDepthStencilImage`)
  keep the device-wide flag, as Vulkan's render-pass scope puts them outside a pass.

Verification of that build on the device (one workload at a time):
`a740-clear-attach-route-probe` 64/64 case-runs, `RESULT: PASS (0 failing case-runs)`;
`a740-lrz-tile-probe` 16/16 cases PASS.  No new timing or FPS claim is made for the
gate completion itself; the gate's cost was measured earlier on the folded p67 line
and is recorded in `0008`'s header.  Logs: `/tmp/opencode/route-probe-audit-drop.log`,
`/tmp/opencode/lrz-probe-audit-drop.log`.

## Drop audit of the pushed branches, and the re-cuts (2026-12-19)

After the audit drops were recorded, every `rm/*` branch on the fork was checked
for dropped content.  Eight were clean as they stood: `rm/tu-format-list-tiling`
(all seven commits are release 0004/0005/0009/0010/0014/0050/0064), `rm/tu-lrz`
(0071 + 0066), `rm/tu-pipeline-draw-state` (three, all in the line),
`rm/tu-ubwc-compat` (0006 + the restored 0011/0012), `rm/nir-offset-wrap` (not
dropped; still no MR until built and measured), `rm/tu-generic-clear-a7xx` (the
old MR branch, two hoists only, gate absent), `rm/tu-generic-clear-hoists` (the
new MR branch), and `rm/tu-sparse-residency` - its pushed commit is the corrected
model (the diff removes the stale gates; no create or query refusal, no
`VK_ERROR` anywhere), superseded by !47479 and kept as the record.

Five carried dropped commits and were re-cut, each force-push pinned with
`--force-with-lease` to the recorded remote tip:

- `rm/release-stack-8be58d950fd` was the pre-audit 54-commit stack and still
  carried `0008`, `0013`, `0015`, `0016`, `0017`, `0023`, `0061`, `0075`,
  `0077` and the two sparse commits that left the release line (`0051` now waits
  on !47479).  Re-pushed from the ship line itself: `tmp-audit-restore`
  `363c68b596c`, 44 commits onto `8be58d950fd`.
- `rm/tu-ccu-clean` carried `0013` and `0015`.  Re-cut to the one kept commit,
  `0bdcc42a8a6`; its diff is content-identical to the original (only hunk line
  numbers move, the dirty-tracking commits below it are gone).
- `rm/tu-clear-hoists` carried `0023`.  Re-cut to the six kept commits
  (0019/0020/0021/0024/0048/0062 equivalents), tip `deed88195f1`, cherry-picks
  clean.
- `rm/tu-copy-hoists` carried `0016` and `0017`.  Re-cut to the six kept commits
  (0018/0022/0036/0041/0037/0068 equivalents), tip `bd25e8e041f`.  The one
  conflict - `0018`'s rewritten ladder was authored over `0016`/`0017` - was
  resolved to the line's own `0018` text: every code line of the resolved commit
  appears in `patches/0018-*.patch`, the only difference being one comment's
  wording (the line's is longer), so nothing of the dropped pair survives
  beyond what release `0018` itself subsumes.
- `rm/tu-copy-image-ubwc` carried `0016` and `0017`.  Re-cut to the single
  kept `0018`, `d3b21446956`, tree-identical to the resolved commit above.

A subject-pattern sweep over all thirteen remote `rm/*` branches after the
pushes reports clean.  The re-cut topic branches keep their old base
(`f44daa52b38`); if any of them ever becomes an MR it gets re-cut onto current
main the way `rm/tu-generic-clear-hoists` was.  No per-branch rebuild was run:
the re-cut content is commit-identical to what the 44-line build already
carries (the `0018` comment aside), and the line's gates passed on it.

## Everything onto upstream/main 7b0e7e5b942 (2026-12-19, later)

`upstream/main` moved a second time the same day (`46414519dbf` ->
`7b0e7e5b942`; `8be58d950fd` stays an ancestor, +111 commits, only 14 of them
touching `src/freedreno/`, none touching `tu_clear_blit.cc` or
`freedreno_ubwc.h`; a `comm -12` of upstream-changed against line-changed files
is empty). On the owner's instruction everything moved onto the new tip in one
pass:

- **Audit lines rebased, zero real conflicts.** `tmp-audit-restore` (44) and
  `tmp-audit-drop` (42, rebased on its own merge-base `a32484a3b87` with the
  line's `8be58d950fd` as upstream side after one aborted attempt) replayed
  clean. Verified the honest way: the sorted set of `+`/`-` lines of each
  line's full diff against its base is identical before and after the rebase,
  so no code change rode along with the move. Tips: restore `997701e281f`
  (was `2a296d1008f` before the 2026-12-20 message cleanup), drop
  `b2e2c53ce1f`.
- **All ten live branches re-cut onto `7b0e7e5b942` by cherry-pick from the
  rebased line**, then force-pushed with `--force-with-lease` pinned to the
  recorded remote tip. Two branches conflicted in the `tu_debug_flags` enum /
  debug-options table (`rm/tu-ccu-clean`, `rm/tu-pipeline-draw-state`): the
  cherry-pick's context wanted to drag in the whole stack's debug flags
  (`NO_LRZ_MEMO`/`NO_EOCB_CLEAN` comments and flags that belong to *other*
  commits on the line); each was resolved to the commit's own lines only, and
  the resulting diffs were checked line-for-line against the line's per-commit
  diffs. A per-commit sweep over all 23 cherry-picked commits reports every
  one content-identical to the line (or old-branch) version. Tips after the
  2026-12-20 commit-message cleanup (see the last section):
  `rm/nir-offset-wrap` `10fe026c998`, `rm/tu-ccu-clean` `3cec7b54d1c`,
  `rm/tu-clear-hoists` `0da03cfb348`, `rm/tu-copy-hoists` `c5c28615da1`,
  `rm/tu-copy-image-ubwc` `a2c3a3072f2`, `rm/tu-format-list-tiling`
  `cf829b3413c`, `rm/tu-lrz` `1b3f0f97576`, `rm/tu-pipeline-draw-state`
  `d9a0ebde951`, `rm/tu-ubwc-compat` `f57172de869`,
  `rm/tu-generic-clear-hoists` `623c2bdefe0` (the !47617 replacement MR
  branch; its rewritten commit messages survive the cherry-pick).
- **Release branch renamed with the base.** `rm/release-stack-7b0e7e5b942`
  (`tmp-audit-restore`, 44 commits) pushed; the old
  `rm/release-stack-8be58d950fd` deleted on the remote and locally. The two
  keep-as-record branches are untouched: `rm/tu-generic-clear-a7xx` (awaits the
  owner closing !47617) and `rm/tu-sparse-residency` (superseded by !47479).
- **Patch bundle re-exported and re-verified.**
  `scripts/dump-patch-stack.py` onto `7b0e7e5b942` rewrites the 44 files
  (hunk offsets only); `scripts/apply-patch-stack.sh` over
  `patches/RELEASE-STACK.txt` on a clean `7b0e7e5b942` tree lands
  `fe471c5738c64a9c12f1ba1c2bf3a23d642b51f2`, the same tree
  `tmp-audit-restore` carries. `patches/INDEX.md` regenerated with the apply
  test on the new base (44 released, 0 dead paths) and `patches/stacks/`
  rewritten.
- **New build.** `out/audit-conformance-44-newbase` from the rebased line,
  `.so` sha256 `21f9afeed0d4323bb5...`, identity `git-2a296d1008`.

### Gates on the new base (A740, 2026-12-19)

- Probe battery (`results/audit-conformance-44-newbase-battery.log`): **PASS=21
  of 29**, same verdicts as the old-base run. The 6 NOT-BUILT probes are the
  same set never built in any battery run (not a regression). The two
  `VK_ERROR_FEATURE_NOT_PRESENT`/crash reds
  (`a740-sparse-layout-gate-probe` vkCreateDevice -8, `a740-sparse-unbind-probe`
  segfault) reproduce identically on the old 44-line build — pre-existing.
- vkd3d matrix: identical to the old-base run.
- `format-list-base` probe: 2×EXACT (A/B match, D/E match) on the 44-line.
- `clearval` and `lrz-tile`: PASS/PROBE-PASS.

### `rm/nir-offset-wrap` — first build and A/B (A740, 2026-12-19)

- Build `out/nir-offset-wrap-v1` (`git-18228c871e`, `.so` sha256
  `0a7654f6e89f3679...`), on top of `7b0e7e5b942`.
- New probe `tests/a740-offset-wrap-probe.c` (compute, 64 uvec2 stores at
  indices `0x20000400+k`, stride 8, so the byte offset crosses 2^32 and the
  wrapped targets `8192+8k` stay inside a 16 KiB buffer; robust buffer access
  on). SPIR-V in `tests/a740-offset-wrap-comp-spv.h` (regen
  `scripts/gen-offset-wrap-spv.sh`), wired into `scripts/build-test.sh` and
  `scripts/probe-battery.sh`.
- **0/64 landed, 0 stray** on the 44-line without the patch
  (`results/nir-offset-wrap-line-without.log`, `git-2a296d1008`).
- **64/64 landed, exact values, 0 stray** on the patched build
  (`results/nir-offset-wrap-fixed.log`, `git-18228c871e`).
- Full probe battery on the patched build
  (`results/nir-offset-wrap-v1-battery.log`): PASS=20 of 29 — same as the
  44-line, with the format-list red **byte-identical** to the recorded upstream
  run (`device-2026-12-17-format-list-base-upstream.log`), so no regression
  from this change.

This closes the "no build/measurement" blocker on `rm/nir-offset-wrap`. The
original Adreno 840 / Lords of the Fallen numbers remain K11MCH1's report (not
this tree's). The fix restores a de-facto wrapped-offset behaviour that the
driver had before `offset_shift`; by SPIR-V rules dropping the out-of-bounds
store was allowed, so it is not a conformance fix.

### MR / branch scan (2026-12-19)

- Fetched all 2547 `refs/merge-requests/*/head` from upstream. No other MR
  touches `nir_lower_explicit_io.c` with an offset-wrap fix (the 12 that touch
  the file are shared-variable/raw-access/64bit-indexing/multiview/CI work),
  and no format-list/mutable-tiling MR from another author exists (all
  format-list commits in `--all` are this fork's). `rm/nir-offset-wrap` is
  unique.
- `mr/47041` (Danylo, "tu: Enable generic clear on all A7XX") is already
  merged. `mr/47617` ("tu: hoist generic clear layer setup") is content-identical
  to `rm/tu-generic-clear-hoists` (`git diff` empty) — close !47617 in favour of
  the re-cut branch on the new base.
- Sparse: `mr/47479` open (supersedes our !47454); `mr/44876` (Yassin, RFC) is a
  different approach that rejects mutable sparse format lists — not compatible
  with our AGENTS.md rule.
- Android: no Android fork branch existed. `rm/android-ndk-build-fixes` is cut from
  `7b0e7e5b942` in two commits carrying `patches/android/0902` (NDK r29
  cross-build fix: `buffer_handle_t` in the stub and its uses, then the meson
  warning flag);
  `0904` is the same offset-wrap fix as `rm/nir-offset-wrap`. Banners-Turnip
  AIO contributes nothing else for A740 at this base (surveyed in
  `docs/android-banners-line.md` / `docs/android-kgsl-patch-survey.md`).

## Commit-message cleanup (2026-12-20)

Commit messages on every fork branch were shortened to Mesa style: the
rationale, constraints, debug knobs and trailers stay, while lab-local
evidence (result logs, build paths, probe/benchmark narration, status prose)
was removed. The patch files keep that old evidence below a `---` fold and
carry the clean commit message above it. No trees changed, every fork branch
was rewritten, and the remote branches were force-pushed with
`--force-with-lease` pinned to the previous remote tip (the local test
branches were rewritten in place; `rm/tu-format-list-tiling` and
`rm/tu-sparse-unbind` were unchanged). The Android branch `rm/android-ndk-r29`
was renamed to `rm/android-ndk-build-fixes` and split into two commits the
same day: `8a3dd8ac7d4` (`buffer_handle_t` stub and its uses) and `503685fd223`
(the Android-only meson warning probe). It contains only the Bionic/NDK cross-build fixes,
no KGSL changes.

| branch | before | after |
|---|---|---|
| `rm/android-ndk-build-fixes` | `bae016014b4` | `503685fd223` |
| `rm/gc-ccu-test` | `c95a6aa03a7` | `dfc738f4444` |
| `rm/gc-wfi-test` | `7a3db2abd45` | `82ffa50277c` |
| `rm/nir-offset-wrap` | `5f26205c410` | `10fe026c998` |
| `rm/quirk-test-on` | `49c2fc97ad3` | `d97c7a54ce1` |
| `rm/release-stack-7b0e7e5b942` | `2a296d1008f` | `997701e281f` |
| `rm/tu-ccu-clean` | `e6aa7a68dfa` | `3cec7b54d1c` |
| `rm/tu-clear-hoists` | `c940553b4bd` | `0da03cfb348` |
| `rm/tu-copy-hoists` | `02b2c1a74ea` | `c5c28615da1` |
| `rm/tu-copy-image-ubwc` | `6d1ca282b1e` | `a2c3a3072f2` |
| `rm/tu-format-list-tiling` | `cf829b3413c` | `cf829b3413c` |
| `rm/tu-generic-clear-a7xx` | `b744c8dfced` | `24a954800a5` |
| `rm/tu-generic-clear-hoists` | `a0f6c87d775` | `623c2bdefe0` |
| `rm/tu-lrz` | `67b507cc5b3` | `1b3f0f97576` |
| `rm/tu-pipeline-draw-state` | `68048076859` | `d9a0ebde951` |
| `rm/tu-sparse-residency` | `c32170a6c69` | `5374b1ce817` |
| `rm/tu-sparse-unbind` | `27edf507520` | `27edf507520` |
| `rm/tu-ubwc-compat` | `3cc3bfeb70d` | `f57172de869` |

## The spec audit of the armada rule and the package import (2026-12-29)

The audit (`docs/analysis.md` 21.14) retired the non-spec `TU_Z_MUTABLE`
rule from the working trees: `trees/abl-drop`'s `tu_image.cc` is back to the
`release-27.0.0-p84` tip (working tree dirty against the campaign HEAD), and
`armada/packages/armada-turnip` dropped `0011`/`0012` in favour of the spec
track imported as `0029`-`0036` - format-patch of the p84 commits
`6957f0a3af6`..`fe4e9a3bd93`, the eight patches applied with `git apply` to
the package base `3cab3758c7c` both alone and inside the full 24-patch
package sequence, all OK. The package build and a device re-measurement were
not run; `packages/mesa` (26.3.1) still carries its own `0011`/`0012` copies
and needs the same treatment once the tarball base is verified. The
64-bit/BC no-list question is resolved: every member of those synthesized
classes carries swap WZYX (enum value 0), `tu6_format_list_has_swaps()`
answers false, and `swaps_are_uniform()` is never consulted - model and code
agree with the 94 EXACT / 0 MISMATCH suite.
