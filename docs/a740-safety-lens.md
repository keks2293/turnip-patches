# Safety lens: how to review a patch in this line for correctness

Instrument, not a report. Use it before shipping any candidate, and when re-reading the
shipped line. The verdict of a run with this lens is a separate dated document.

## Why a lens and not just the gates

Every gate we own is an instrument we wrote, run on shapes we chose, on a device we have. A
pixel gate proves the negative half only: it says "on these shapes nothing went wrong". Two
defects in this line passed the 15-probe battery, the tile-resolve gate and the render-pass
attachment hashes, and both were found by reading the model, not by measuring:

1. **A predicate true for the measured shape and false for another shape.** `0008` applied
   `has_generic_clear` without a per-pass gate, so a pass that loaded instead of cleared got a
   generic clear it never asked for and rendered with the wrong colour. Every colour test we
   had used clear-only passes. It shipped as `27.0.0-devel-p65` and the release was withdrawn;
   the gate is in `0008` now.
2. **Cached state trusted beyond the writers the model knows.** Candidate `0071` (the per-image
   "LRZ memory is initialised" memo) cleared the memo in `tu_image_bind()`, but a sparse rebind
   goes through `tu_bind_sparse_image()`, which queues page-table updates on the submit and
   never calls `tu_image_bind()`. A sparse depth image could keep trusting LRZ memory whose
   bytes had just been swapped. No probe of ours binds sparse pages into a depth image, so
   nothing failed. Fixed by excluding sparse images from the memo trust
   (`tu_image_lrz_memo_trusted`).

Both were found by asking one question: *what does this patch now believe, and who could make
that belief false without the code noticing?*

## The five classes

For every patch: name the state or predicate it changes, list every way it can stop being
true, then check which of those ways the code can see. A finding is a way it cannot see.

**A. Predicate too wide.** The new behaviour is guarded by a condition that holds for the shape
we measured and not for every shape that reaches it. Look hard at guards built from one pass's
properties used to decide for another pass, from a format list, from an extent or sample count,
from `image_view != NULL`, or from "the common case". A hoist of a per-item setup is a claim
that a value is invariant: name the registers, then find the item that would have emitted a
different value. Type case: `0008`.

**B. Cached state without an invalidation path.** Any new flag, hoisted setup, cached
descriptor, cached address or "already done" bit. Enumerate the invalidators: bind, rebind
(sparse), resize, destroy and recreate, reset of command buffer, pool or device, record versus
submit, binding memory to a different image, an import (AHB, DMA-BUF), an alias, a view with a
different subresource range, a rebind through a *different code path* than the one that clears.
Type case: `0071`.

**C. A writer the model does not know.** The patch assumes only a render pass, or only the CPU,
touches something. The routes to check are always the same: a compute shader
(`STORAGE_BINDING`), `vkCmdCopyImage` / `vkCmdCopyBufferToImage` / `vkCmdBlitImage`
(`TRANSFER_DST`), `vkCmdClearDepthStencilImage` / `vkCmdClearColorImage`,
`vkCmdUpdateBuffer`, a host write through mapped memory, an external memory import,
`vkCmdBindSparse`, another queue. A whitelist of usage flags is the good pattern - it fails
closed for an extension nobody has audited yet. An audit of call sites is the fragile one: it
has to be redone for every extension, which is why `0071` was rewritten this way.

**D. Shape and view assumptions.** Mip levels, array layers, view base and count differing from
the image's, aspect masks (`D24_UNORM_S8_UINT`, `D32_SFLOAT_S8_UINT`), multisample counts,
formats whose fast-clear or UBWC representation differs from the tested one, images created
with `SPARSE_*`, `MUTABLE_FORMAT` with an empty view format list, `DISJOINT`,
fragment-density-map offset, `SUBSAMPLED`, YUV with a siting or range the test did not use.

**E. Lifetime and ordering.** Object destroyed while recorded commands still reference it; a
command buffer recorded and never submitted; recorded once and submitted twice; reset flags;
secondary command buffers, in particular one executed inside a render pass, where the primary's
state is invisible to the secondary's own decision code (`tu_lrz_init_secondary` sets
`fast_clear = true` unconditionally with `image_view == NULL`); a decision taken at record time
about work that may never run; two queues; a submit that fails or faults on the GPU after the
CPU already committed its bookkeeping.

## Reporting

- One line per finding: `path:line: <severity>: <problem>. <fix>.`
- Severity: `critical` (wrong pixels or a hang on a legal application), `high` (wrong pixels on
  a legal but unusual application), `medium` (unsound in theory, no reachable legal application
  found), `low` (a comment or doc claims more than the code does).
- Quote the guard or assignment being blamed. A finding without `path:line` and the expression
  is not a finding.
- Name the class, and the invalidator or shape the code cannot see.
- No praise, no summary of the patch, no restating its header. A clean patch gets `NNNN: clean`
  and the strongest argument that it is.
- Review is read-only. The driver owner decides what to fix, price and gate.

## Verifying a finding before acting on it

A reviewer's finding is a hypothesis about a model, and a wrong one costs a shipped regression
if it is "fixed" by narrowing behaviour that was fine. So each finding is confirmed here, in
the code, before anything changes:

1. Read the quoted line and the call path that reaches it. Confirm the expression is the one
   blamed and that the claimed shape or invalidator is reachable through legal API calls.
2. Say which of two things it is: a hole with a reachable application (fix, gate, price), or a
   theoretical unsoundness with no reachable application (document it in the patch header, do
   not narrow the driver - a narrowing costs performance and buys no correctness).
3. If fixed, re-run the gates the patch was shipped with, and re-export the patch. A fix that
   changes the command stream needs the command-stream census too.
