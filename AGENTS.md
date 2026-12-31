# AGENTS.md

Rules for AI agents working in this repository. They come from the review of
mesa!47454 (see `docs/mesa-fork-branches.md`, "The sparse residency review").

## Check the API contract before adding a refusal

- Read the exact allowed return codes first. `vkCreateImage` may return
  `VK_SUCCESS`, `VK_ERROR_OUT_OF_HOST_MEMORY`, `VK_ERROR_OUT_OF_DEVICE_MEMORY`,
  `VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS_KHR`,
  `VK_ERROR_COMPRESSION_EXHAUSTED_EXT`, `VK_ERROR_UNKNOWN` or
  `VK_ERROR_VALIDATION_FAILED` - neither `VK_ERROR_FEATURE_NOT_PRESENT` nor
  `VK_ERROR_FORMAT_NOT_SUPPORTED`. Do not replace one invalid code with another.
- Do not reject a legal request to protect a driver invariant. An image with
  `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` and no `VkImageFormatListCreateInfo`
  means "compatible with everything" and must not be refused. A format query
  also cannot see the extent or all create-time inputs, so it cannot be used to
  reject a combination the create path handles differently.
- Fix the implementation so the legal case works; do not shrink the API.

## Probes and defences stay inside the Specification

- A probe's PASS/FAIL verdict may only rest on shapes whose result the
  Specification defines. A shape with an undefined result - two render passes
  with no barrier between them (`renderpass-multipassorderingnote`), a NULL
  binding, an invalid `vkCreateImage` input - may be measured for information,
  clearly labelled, but must never gate the probe: a driver "failing" such a
  shape has violated nothing, so its failure is not evidence of a bug.
- To call something a bug, first cite the legal shape and the spec text that
  defines its outcome. No legal shape, no bug.
- A patch must not defend against what the Specification forbids or leaves
  undefined: no guards on missing barriers, no refusal of invalid bindings, no
  device quirk whose necessity rests on an unspecified shape. If such
  hardening is kept anyway (as `rm/tu-generic-clear-a7xx` is, explicitly), it
  must be described as hardening in the unspecified region - restoring a
  de-facto guarantee - never as a conformance fix, and it must not be priced
  or gated on undefined-shape probes.

## Evidence and claims

- A number is evidence only for the change you isolated. In !47454 the 962
  "new passes" were produced by the patch's own create refusal, not by the
  layout change; without that refusal they passed with the old layout too.
- Before defending a hunk, remove it and check whether the result changes.
- State what was not measured. `dEQP-VK.api.*` was not run; do not present a
  sparse-suite result as proof for common API paths.
- Do not claim a feature gain for DXVK/vkd3d without checking the properties
  those layers require (for example `sparseResidencyStandard2DBlockShape`).
- Never edit or post to Mesa merge requests. Draft text in the conversation and
  let the user post it; the user owns MR descriptions and the push.

## Widen a behaviour-enabling set only on measurement

- Any change that lets one more case take a special path - a compat class or allowlist, a
  quirk, a fast path, a capability bit, a feature gate, a "treat X as Y" rule - turns an
  assumption into user-visible behaviour. What it asserts is about the hardware or the
  Specification, not about the code around it, so the code cannot be the source of the
  answer.
- Structure gives hypotheses, never conclusions. An identical data layout, an analogous
  driver in another vendor's tree, a spec sentence that seems to imply it, "the blob does
  not list it, but it surely works" - every one of these has been wrong here. The standing
  counter-example: two formats sharing a texel layout reinterpreted each other with
  corrupted results on A740 (`0012`, `0006` in `patches/`, freedreno_ubwc.h compat table).
- Before shipping such a change, write down the experiment whose outcome differs between
  "the assumption holds" and "it does not", and run it on every device that inherits the
  property. Ask separately whether the change is observable at all in the tests being
  quoted: if they pass in both arms, they measure nothing here, and the honest record is
  "not covered", not "CTS is green".
- Measure the shape where the assumption can break, not just a representative one: the
  boundary case is the point. `results/mr47708-roundtrip-a740-*-sizes.log` shows 8x8,
  16x16 and 32x32 passing a case that 64x32 corrupts, so a probe that stops at the small
  size certifies nothing; cover each member of a widened set, not one of them.
- Prefer the explicit narrow list to the rule that generalises: a list states what was
  checked, a rule states what was assumed. Narrowing costs an optimisation, widening costs
  wrong data. When the wrong direction has already shipped, treat a failure as evidence the
  whole family is unverified, not as one bad row.
- Say which of the two you have: cite the probe and its log next to the change, or state in
  the patch note and the release record that the row is inferred and unmeasured. An
  inferred change does not enter the release stack on the strength of reasoning alone.

## Measure with gpu-ratemeter, not only the repo's synthetic

- A performance claim or MR price must not rest on this repo's synthetic
  benchmarks alone (`tests/a740-*.c`, `scripts/run-bench.sh`, the rp-bench
  vehicle). Run the matching gpu-ratemeter subtests as an independent check:
  https://gitlab.freedesktop.org/mesa/gpu-ratemeter - `vk.pix`, `vk.prim`,
  `vk.imgbw`, `vk.bufbw`, `vk.latency`, `vk.cs_launch`, and `vkd.*` for dynamic
  state. Pin the GPU clock first (`scripts/gpu-clock-pin.sh`) and pass
  `-freq=<MHz>` so the numbers are per clock; keep the CSV beside the repo's own
  log.
- gpu-ratemeter prices isolated microbenchmarks; it does not replace the
  shape-specific probes or the conformance gates. Use it to show a change is not
  a pixel/prim/bandwidth/latency regression, and to make numbers comparable
  across drivers and API layers.

## Save RAM on this 7.3 GiB box

- The host has 7.3 GiB of RAM shared with the desktop; OOM kills have already
  taken out `gpu-ratemeter`, `kwin_wayland` and `plasmashell`. Check `free -m`
  before a heavy job and keep headroom.
- One heavy job at a time: no two builds/probes/benchmarks in parallel, and
  never a build beside a GPU workload (already a rule above).
- Cap build parallelism: `-j2` at most for Mesa and CTS, including the link
  step; prefer lld/gold and `-Wl,--no-keep-memory` when linking large test
  binaries. Reuse ccache instead of rebuilding.
- Keep build trees and caches on `/var`; `/tmp` is tmpfs (RAM). Use
  `/tmp/opencode` only for small logs.
- Stream long outputs to a file/`tail` instead of holding them in shell
  variables or piping into memory; stop background jobs when done, and after a
  suspected OOM read the previous boot with
  `journalctl -k -b -1 | grep -iE 'oom|killed process'`.

## Reuse the repo before improvising

- Before doing a task you do not know how to do, search the repo first:
  `docs/`, `scripts/`, `container/`, `image-build/`, `README.md`. If a recipe
  or script already exists, run it instead of inventing a parallel path.
- If nothing exists, do the task, then record the procedure where the next
  agent will find it (a `docs/` section or a `scripts/` entry).

## Follow the driver model, not a guessed invariant

- Driver internals are the maintainers' call. When a maintainer says a change
  is unnecessary, verify their model in the code and spec instead of defending
  a locally invented rule.
- The sparse mip tail is emulated and bound as an opaque region; its tile mode
  does not matter, and it only has to be at least as large as the hardware
  tail. A linear image can put the whole image in the mip tail and report a
  non-standard block size - as in mesa!47479.
- Keep invariants as asserts where they describe the driver's own layout
  (`tile_mode == TILE6_3 || mip_tail_first_lod == 0`); do not turn an assert
  into an error return just to avoid a crash.
- When maintainers converge on another MR, adopt their approach and drop the
  rejected one instead of re-arguing it.
- Upstream patch hygiene: short code comments, no review history or pivot
  narratives in code; put the reason for a removal in the commit body; split
  helper moves/refactors from behaviour changes; reuse existing predicates
  rather than duplicating the same condition.
