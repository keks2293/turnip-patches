# Patches

Provenance of the three **ArmadOS image patches**, which live in
[`armada/`](armada/) and are **not** part of a Turnip release: they are
substituted into the mesa RPM spec by `../image-build/build.sh` when the device
image is built (see `../image-build/README.md`), and the extras of the `armada`
build path (`../scripts/build-line.sh armada`, `stacks/extras/armada.txt`), which
is the Mesa 27 form of the same thing: the release set plus these three. Patches
0004 and up are the driver stack — see the README; they are applied to the source
tree and they are what a release carries.

Patches are applied on top of the version pinned in `../image-build/BASE.env`.
Each entry's `source` is an upstream URL pinned to a commit, or `armada` if it
is original; a URL source with no `notes` is verbatim. `notes` mean the file was
modified.

- `patches/armada/0001-disable-turnip-sparse-sync.patch`
  source: https://github.com/batocera-linux/batocera.linux/blob/bca5c05d90b606ad859ba2e4e82ab0a515ccb956/board/batocera/patches/mesa3d/001-fix-freedreno-vulkan.patch
  notes: temporary diagnostic workaround for A740 GPU translation-fault storms;
  disables the graphics/sparse-queue cross-sync introduced by Mesa commit
  `0cc0e786e096dca8cfd88d7088ab7e1a0147d045`
- `patches/armada/0002-add-a830-chip-id.patch`
  source: https://github.com/ROCKNIX/distribution/blob/e485495a942daba186d4a8543e18a1ad09c9a5d5/projects/ROCKNIX/packages/graphics/mesa/patches/SM8750/0001-add-a830-chip-id.patch
  notes: modified — ported from ROCKNIX, chip-id additions verbatim. Re-anchored
  2026-12-07 onto `adb5358d556`: the hunk had stopped applying to the base and to
  the ship line alike because upstream added the `0x44050100` (830 family, KGSL)
  row that was its trailing context, and the id this patch adds was still missing.
  One row either way.
- `patches/armada/0002-add-a830-chip-id-mesa26.patch`
  the Mesa 26.2.3 form of the same patch, kept for the image recipe, which pins
  26.2.3; upstream 27 rejects it (`git apply --check` fails, and two of its
  three ids are already upstream). Never goes into a release bundle.
- `patches/armada/0003-ir3-disable-bindless-ubo-const-lowering.patch`
  source: https://github.com/ROCKNIX/distribution/blob/0adbe00f1745512609b289ef9435df897c28b780/projects/ROCKNIX/packages/graphics/mesa/patches/SM8550/0001-freedreno-ir3-vulkan-disable-bindless-ubo-const-lowering.patch
  notes: offsets updated for Mesa 26.2.0

## The release set (`patches/0004-*.patch` and up)

The files above are the device image's; the numbered driver patches next to them are the
release set. They are not hand-maintained: `../scripts/dump-patch-stack.py` writes their
diff bodies from the commits that are actually shipped, keeping each file's prose header
(the reasoning, the measured numbers, the `Relations:` line) and refreshing only the hunk
context. The number -> commits map lives in that script's `STACK` table, and it refuses to
run while a commit of the line has no number, because such a commit would be in no bundle.

Re-exported 2026-12-03 onto Mesa `27.0.0-devel` @ `adb5358d556`: 32 files, applied in the
order of `STACK` into a clean tree at that commit, every one passes `git apply` and the
resulting tree is identical to the ship line (`git diff <line>` empty).

Why the script exists. Comparing the files with the measured line while rebasing showed
that `0014-*.patch` had not described the shipped driver since 2026-11-25: the stack was
moved onto Mesa 27 in one squashed commit and 0014 was rewritten during that move - the
compat-class helper became file-static and `vkCreateImage` started asking the same
predicate the format query asks - while the published file kept the earlier form, in which
`vkCreateImage` open-codes the predicates and the class is substituted at the call site.
Both forms give the same verdicts (the UBWC gate is handed the application's pointer in
both, so a list-less mutable image loses compression either way; only the tiling
predicates see the class), so nothing was broken - but a release built from the files was
not the driver that had been measured. `git log --all -S mutable_views` shows the refined
form in exactly one commit, the squash, and never as its own commit, which is how the
difference stayed invisible.

The same comparison found `exp-14` still living in the measured line: the image inventory
block in `tu_image_init()` (`TU_IMG_INV`, ~40 lines plus `<stdio.h>`, added for the numbers
in `0014`'s header) had never been taken out, so the tree the games ran on called
`getenv()` once per `vkCreateImage`. The release set never carried it - the patch files are
the clean lineage - which is also why `docs/release.md` keeps a grep for that knob.
