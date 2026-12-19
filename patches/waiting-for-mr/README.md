# Patches waiting for an upstream MR

A file here is a change an upstream merge request carries too. The files are
**records only**: they are in no stack, no release bundle and no build recipe,
and their numbers are not reused while they wait. When the MR merges, the
upstream version replaces the file and the number is retired for good; until
then the stack ships without the change and the gap is stated here.

## 0051 - sparse residency self-consistency (waits on mesa!47479)

`0051-turnip-sparse-consistency-combined.patch` is the local port of
mesa!47479 (Danil): a linear sparse image lives entirely in the sparse mip
tail, the format query gate matches the feature gate, and the standard
block-shape properties follow `ubwc_all_formats_compatible`. It left the
release set on 2026-12-19: Danil's MR carries the same answer upstream, and
shipping a local copy beside it would be a duplicate that has to be
re-resolved at every rebase.

What left the release set with it on 2026-12-19:

- the `sparseResidencyImage2D` gate lift, which was the first half of the old
  `0004` (`tu: drop the UBWC gate on sparseResidencyImage2D`). It has no file
  of its own; `0004` keeps its number in the release as the pure predicate
  move it also was (`0004-turnip-format-list-predicate-move.patch`), which
  the format-list patches `0005`/`0010`/`0014`/`0064` build on.

The shapes mesa!47454 was rejected for - the create-time and query refusals -
stay rejected (`docs/mesa-fork-branches.md`, "The sparse residency review";
AGENTS.md). The sparse measurements on record (`dEQP-VK.sparse_resources.*`,
`docs/a740-code-audit-2026-12-01.md`) were made with the sparse change in the
line; they are the history of that work, not claims of a line without it.

When mesa!47479 merges: rebase onto the new upstream, confirm the gate lift
and the mip-tail layout are there, delete this file (the number stays
retired), and update `README.md` and `docs/release.md`.