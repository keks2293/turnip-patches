# turnip-patches

Lifting the `sparseResidencyImage2D` gate in Turnip, which kept vkd3d from
getting tiled resources and made feature level 12_0 unreachable on A740
(Adreno gen2).

Device: Retroid Pocket 6 (aarch64), GPU **Adreno 740 (FD740, a7xx gen2)**,
Mesa 26.2.3, stock driver `mesa-vulkan-drivers-26.2.3-1.fc44.armada.aarch64`.

## The gist in two paragraphs

Turnip only exports `sparseResidencyImage2D` when
`info->props.ubwc_all_formats_compatible` is set - i.e. on gen3 (A750+) and
newer. gen2 has no such flag, so the feature is never exported, vkd3d does
not get `VK_IMAGE_TILING_OPTIMAL` and bottoms out at `TIER_1` instead of
`TIER_2`, and `TiledResourcesTier` 12_0 is unreachable. The hardware and the
kernel are fine: VM_BIND and PRR exist on the device and the driver detects
them. The only obstacle is feature exposure.

Three patches lift the gate and close the hole that lifting it opens: on
A740 a sparse resource must not be linear, otherwise it silently reads back
as zeros.

## Prebuilt driver

Releases: <https://github.com/keks2293/turnip-patches/releases>. The current
one is [`27.0.0-devel-p65`](https://github.com/keks2293/turnip-patches/releases/tag/27.0.0-devel-p65):

| asset | what it is |
|---|---|
| `Turnip_27.0.0-devel_p65.zip` | `libvulkan_freedreno.so` (the tested binary, unstripped), `freedreno_icd.json`, `meta.json` for driver managers, `README.txt`, `SHA256SUMS` |
| `turnip-p65-source-bundle.tar.gz` | the 35 patch files of `patches/RELEASE-STACK.txt` + `HOW-TO-APPLY.txt`: the Mesa base commit, the sha256 of the applied diff, the build command |

The library is `sha256 40859994d9c1d559a5b3478167cf2c9ec3d529b9a6c3dd9adca484eafa7df7c0`
(Mesa `27.0.0-devel` @ `adb5358d556`, stack 0004-0026/0048/0050/0051/0053/0056-0062/0064,
aarch64 Linux/glibc + MSM KMD - not an Android build). It is the binary the 94 EXACT /
0 MISMATCH matrix in `results/test-p65-ship.log` was run on, and re-applying the bundle's
patches in sorted order to a clean `adb5358d556` gives the applied diff
`13f879f3c084ef3ee4b3793a8618053d980821082c6a78bca3c2a67d00ae9ea3` (17 files) - the tree
it was built from, branch `release-27.0.0-p65` @ `5aabec2fcda`.

p65 is one patch over p64, and it is a correctness fix. `VkImageFormatListCreateInfo`
lists the *other* formats an image may be viewed as; the image's own format is always a
legal view, so the set the layout has to describe is `{base} U pViewFormats`. The four
format-list predicates compared only the list members, and the UBWC one short-circuited a
one-member list to true, so an image whose list omitted its base kept tiled+UBWC while the
same set written out went linear: on the 740 `R8G8_UNORM+{R16_UNORM}` reported memreq
0x2000 against the control's 0x1000 and read back with 1536 of 2048 words differing
through the shared view, and `R16_UNORM+{R8G8_UNORM}` was 0x3000 against 0x1000 with 512
differing. With 0064 both spellings report the same memreq and 0 of 2048
(`tests/a740-format-list-base-probe.c`, `results/fmt-list-base-0064.log`), a list that
names only the base keeps the base's own layout, and the suite is unchanged at 94 EXACT /
0 MISMATCH. 0064 claims no timing number. Two things are not claimed for the release
either: targeted Vulkan CTS was not run, and the per-patch GPU numbers in the patch headers
were measured on the pre-rebase branch. The line as a whole is measured on this base:
against a clean no-patch build of the same commit it is **-13.24% gpu_ns with the render
mode forced to GMEM and -9.61% under the default tuner** on a five-pass 1080p chain
(`results/bench-p63-stack-vs-stock27.log`).

Both assets were re-downloaded after publishing and checked on the device: hashes as above,
`SHA256SUMS` inside the zip passes, the extracted library reports
`Turnip Adreno (TM) 740` / `Mesa 27.0.0-devel`, the suite re-run on it gives 94 EXACT /
0 MISMATCH, and the downloaded bundle re-applies onto `adb5358d556` to the same
`13f879f3c084...` (`docs/release.md`, "Provenance of `27.0.0-devel-p65`").

0009 is back on the line since p62: an NV12 image created with
`VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` keeps its tiling instead of being forced linear.
Priced natively (`tests/a740-nv12-bench.c`, ABBA, all runs at the top pstate, plane bytes
byte-exact in both arms - `results/nv12-0009-ab.log`): the mutable phase (same texel
traffic, baseline allocates linear, candidate TILE6_3 without UBWC) is **-17.55% gpu_ns**,
15x the candidate's own spread but only 0.7x the baseline's, whose three runs straddle
939 us to 1 177 us; the mixed phase (`vkCmdCopyImage` plain<->mutable, both directions, so
the copy is TILE6_3<->TILE6_3 instead of TILE6_3<->linear) is **-53.75%**, 216x the
candidate spread; and the plain phase (NV12 without MUTABLE, a code path 0009 does not
touch) moves -0.91%, i.e. the internal control is flat. The ArmadOS
device-image patches 0001-0003 are still not here - they live in `patches/armada/` and get
substituted into a distro's mesa spec (see `image-build/README.md`).

p63 shipped 0009 with two stale texts; p64 rewrote them inside the patch (the comment says
the image loses UBWC but keeps its tiles, the message says "Disabling UBWC"), so the source
line and the binary describe the same behaviour; that release changed nothing else and
re-ran the suite on the new library (`results/test-p64-ship.log`).

The tags, releases and assets of the earlier stacks (`27.0.0-devel-p14`, `-p61`, `-p62`,
`-p63`, `-p64`) were removed on 2026-12-04, when the repository history was squashed to one
commit. Their composition, hashes and verdicts stay in the History table of
`docs/release.md`, and every one of those stacks is a prefix of the patch set in this
repository: `patches/RELEASE-STACK.txt` minus the patches newer than it.

Run against it without installing anything:

```sh
unzip Turnip_27.0.0-devel_p65.zip -d turnip-p65
export VK_DRIVER_FILES=$PWD/turnip-p65/freedreno_icd.json
vulkaninfo --summary | grep -E 'deviceName|driverInfo'
```

The pipeline cache UUID is derived from the build id, so the first run after
swapping the driver rebuilds `vkd3d-proton.cache`; that is expected. How the
release is made and what to check before publishing - `docs/release.md`.

## What's here

| | |
|---|---|
| `docs/analysis.md` | the analysis: symptom, cause, measurements, applicability boundaries, reproduction; `docs/rp6-vkd3d-analysis.md` - the original short analysis (21.09.2026) it grew out of; `docs/a740-cts-bench-validation.md` - targeted CTS and deterministic benchmark gate for 0015-0026; `docs/a740-architecture-audit.md` and `docs/a740-small-rp-autotune.md` - A740 render-mode/tiling and small-renderpass autotuner evidence |
| `docs/mesa-27-plan.md` | the move to Mesa 27.0-devel: the rebase matrix of 0001-0014, what changed upstream, the build rules with the cache in `/tmp` |
| `docs/release.md` | how a driver release is made here: the tree that must be built, the hashes to record, the checklist before publishing |
| `patches/` | the release set is the 35 files listed in `patches/RELEASE-STACK.txt` (0004-0026, 0048, 0050, 0051, 0053, 0056-0062, 0064), regenerated from the shipped commits by `scripts/dump-patch-stack.py`; the other numbers in the directory (0030, 0033, 0034, 0036-0042, 0044-0047, 0052) are measured candidates that are in no release, and 0045/0046 are alternatives to each other; `patches/armada/` - the three ArmadOS image patches (0001-0003), which are not part of a release; `patches/diag/` - diagnostic-only 0027-0032 and the nv12-ab kit; `patches/dropped/` - retained provenance (the 0009 drop-and-restore note; 0035 and 0049 were deleted, their sha256 recorded under "Relations"); `PATCHES.md` - the origin of the armada trio and why the release files are generated |
| `experiments/` | `exp-1`-`exp-15` - **not** for commit: reproducible checks of the analysis' conclusions (exp-12 was retired 18.11, the verdict is in `analysis.md` §21.9) |
| `tests/` | `rp6-vkd3d-sparse-test.c`, `a740-copy-mutable-probe.c`, `a740-format-list-base-probe.c`, `host-format-list-gate-table.c` (host-side, no GPU: the 0064 gate enumerated over the compat table for gen2 and gen3), `a740-clear-attachments-probe.c`, `a740-unaligned-i2b-probe.c`, `a740-secondary-dirty-probe.c`, `a740-secondary-tessellation-suspend-probe.c`, `a740-candidates-bench.c`, `a740-0018-copy-bench.c`, `a740-staged-copy-batch.c`, `a740-copy-buffer-regions-probe.c`, `a740-buffer-image-regions-probe.c`, `a740-query-reset-probe.c`, `a740-lrz-clear-probe.c`, `a740-image-copy-regions-probe.c`, `a740-blit-regions-probe.c`, `a740-gmem-store-layers-probe.c`, `a740-image-clear-ranges-probe.c`, `a740-depth-clear-mips-probe.c`, `a740-lrz-tile-probe.c`, `a740-rp-bench.c` (the
many-tile / many-renderpass measurement vehicle, with `a740-rp-*.glsl` shaders) +
shaders; every result was obtained with these probes/tests |
| `scripts/` | build and runs, including the experiment script, game launch (`run-game.sh` with `GAME=re4|teardown`, `run-game-ab.sh` for alternating ICD rounds, `stutter-report.py` and `stall-cause-{sampler,report}.py` for the frametime tail and its system-side causes, `game-menu-ab-report.py` for a fixed-window game A/B with scene/clock/memory gates, `with-agent-off.sh` to run any command with the agent stopped and reopen it afterwards, `clean-tmp.sh` for the tmpfs-is-RAM precondition), and the CTS/benchmark runners (`run-cts.sh`, `select-cts-cases.py`, `summarize-cts.py`, `run-bench.sh`, `summarize-bench.py`, `run-staged-copy-ab.sh`, `run-rp-bench-ab.sh` + `curate-rp-bench-log.py` for the many-tile vehicle,
`rp-mode-map.sh` + `rp-mode-map-report.py` + `rp-mode-map-decisions.sh` for the GMEM/SYSMEM crossover map, `rp-mode-patch-check.sh` + `-report.py` to measure a decision change over that grid with one build on both arms, `rp-mode-tile-counts.sh` / `rp-mode-map-fit.py` / `rp-mode-draw-slope.py` for what terms the estimator can express at all, `rp-cs-census.sh` + `rp-cs-census-report.py` (RD dumps decoded with cffdump) and `rp-flush-census.sh` for the packet and wait structure of a frame, `gpu-clock-wrap.py` + `clock-attribution.py` to record the devfreq state a GPU number was taken at) |
| `container/` | toolchain Containerfile (there is no compiler on the device) |
| `image-build/` | copy of the mesa package build recipe for the image: the Mesa version pin, how `patches/armada/` gets into the RPM |
| `results/` | filtered run logs: stock, patches, both experiments, the game (`results/raw/` - full logs, outside git) |

Patches 0001-0003 are ArmadOS image build patches and live in
`patches/armada/`. They are not driver work and they are not part of a Turnip
release: a release carries 0004 and up (`docs/release.md`). They ship here so
that the stack is complete in one place. How they get into the mesa RPM -
`image-build/build.sh` (a recipe copy, self-contained, nothing required
from any other repository), the version pin - `image-build/BASE.env`, the
origin of each and the external sources - `patches/PATCHES.md`. The build
image has its own copies: they must not be removed from there - the image
build would break, in particular the workaround for A740 GPU faults would
be lost.

## Patches

| Patch | What it does | Verification (stock -> patches) |
|---|---|---|
| **0001** | disables cross-sync between graphics and sparse queues - works around translation-fault storms on A740 | image patch, source and notes - `patches/PATCHES.md` |
| **0002** | adds the A830 chip-id (ported from ROCKNIX) | image patch, same place |
| **0003** | disables bindless UBO const lowering in ir3 (ROCKNIX, offsets for Mesa 26.2.0) | image patch, same place |
| **0004** | lifts the gate; adds a create refusal for the sparse+MUTABLE->linear hole | `sparseResidencyImage2D` `0 -> 1`; hole creates `SUCCESS -> FEATURE_NOT_PRESENT` |
| **0005** | implements the upstream TODO: uniform-swap lists stay tiled | probe S: `FAIL` (all zeros) -> `PASS`, both views exact |
| **0006** | the B8G8R8A8 family is unified onto an INT-compatible type | probe T: `memreq 0x100000 -> 0x102000` (UBWC metadata), roundtrip 0/262144 |
| **0009** | NV12 + MUTABLE: drop only UBWC, keep the tiles (removes the only path into the 0004 rejection - no vkd3d patch needed) | probe N: `FEATURE_NOT_PRESENT -> SUCCESS`; dropped 30.11 when a two-round RE4 A/B found no FPS difference, restored 04.12 after `tests/a740-nv12-bench.c` priced the layout natively: mutable phase -17.55% gpu_ns, layout-mismatch copy -53.75%, plane-view byte-exact, 94/94 on the candidate - `results/nv12-0009-ab.log`, `patches/dropped/` |
| **0010** | a list where a single-channel format disagrees with a multi-channel one stays tiled: tiling of the vkd3d typeless-BGRA8 list under UAV | probe V: list `linear -> tiled`; BGRA8 side `roundtrip EXACT 0/262144`; the R32 view diverges from linear in `261120/262144` |
| **0011** | rows for `R16_*` and `R10G10B10A2_*` in `fd6_ubwc_compat_mode()`: the stock table has none, and any vkd3d list with R16 silently loses UBWC | model: 36 -> 44 UBWC classes out of 72; probe CEIL: a ceiling exists (`0x82000`/`0x102000`), the gate removes it. Caveat below |
| **0012** | `_SFLOAT` members in the integer UBWC compat classes of `fd6_ubwc_compat_mode()`: a vkd3d list mixing `_SFLOAT` and integers no longer loses UBWC wholesale | probe U: for five TYPELESS classes the list kept UBWC (`list=0x102000`); an isolated A/B on the stack - exactly 5 log lines. Caveat below |
| **0013** | on A7XX, mark a CCU color clean after `vkCmdCopyBufferToImage`: the CP_BLIT writes stay in the CCU and a blit reader in the same submit sees pre-copy memory | stock: 19 MISMATCH; 0013: 94/94 EXACT, stable over 3 repeats. Form chosen by the exp-15 matrix (lazy bits, nothing per copy) |
| **0014** | a mutable image with no format list answers the tiling predicates with its base format's compatibility class instead of `NULL` | probe NL: 8/8 layouts match the class model, 8/8 roundtrips byte-exact; in-game deposed linear 3801 -> 1631 MiB (-57.1%, model: -57.9%). Caveat below |
| **0015 candidate** | on A7XX+, clears pending `CCU_INVALIDATE_COLOR` / `CCU_INVALIDATE_DEPTH` that `tu_init_hw()` already performed at the start of a primary general command buffer | candidate only: `patches/0015-...`; targeted CTS green; cmdbuf benchmark shows no stable GPU/CPU difference (`results/bench-a740-candidates.log`); no FPS claim |
| **0016 candidate** | `tu_copy_image_to_image()` classifies the destination swapped-format with the destination image's mutability instead of the source's | candidate only: `patches/0016-...`; targeted CTS green; latent on stock A740 layouts, no measured win |
| **0017 candidate** | `tu_copy_image_to_image()` checks destination UBWC reinterpretation with destination image mutability instead of source mutability | candidate only: `patches/0017-...`; targeted CTS green; latent on stock A740 layouts, no measured win |
| **0018 candidate** | the copy-path reinterpretation rule moves into `tu_copy_image_reinterpret()`; tiled UBWC pairs are reinterpreted when both formats share one known `fd6_ubwc_compat_mode()` type; the gen3 blanket `ubwc_all_formats_compatible` widening was reverted | candidate only: `patches/0018-...`; targeted CTS green; isolated gen2 copy benchmark -66.84% GPU p5 / -38.66% CPU p5 in 6/6 rounds (`results/bench-0018-gen2.log`); no gen3 validation pending; no RE4 staging signal; no FPS claim |
| **0019 candidate** | `tu_clear_gmem_attachments()` walks attachment -> rect, emitting per-attachment GMEM clear state and flush once instead of once per rect | candidate only: `patches/0019-...`; targeted CTS green; default clear flat, forced slow GMEM store -15% GPU / -12% CPU as part of the stack benchmark |
| **0020 candidate** | the slow GMEM store path emits the `FD_CACHE_INVALIDATE` / `FD_CCU_CLEAN_BLIT_CACHE` / WFI wait once before the layer loop instead of per layer | candidate only: `patches/0020-...`; targeted CTS green; forced slow GMEM store -15% GPU / -12% CPU as part of the stack benchmark |
| **0021 candidate** | GMEM clear resolve-group IDs, aspect mask and write mask are resolved once per attachment instead of once per rect/layer | candidate only: `patches/0021-...`; targeted CTS green; default clear flat, small forced-path/FDM stack win |
| **0022 candidate** | non-rotated `image → buffer` copies with unaligned VA but 64-byte-aligned pitch use one multi-row blit instead of one blit per row | candidate only: `patches/0022-...`; targeted CTS green; benchmark -80% GPU / -64% CPU, stable in 4/4 rounds |
| **0023 candidate** | after `vkCmdExecuteCommands()`, OR a fixed mandatory dirty mask onto the primary's pending bits instead of resetting all bits | candidate only: `patches/0023-...`; targeted CTS green; secondary benchmark p5 unchanged, no stable win; tessellation/suspend-resume secondary coverage 16/16 pixel-exact on base and candidate |
| **0024 candidate** | emit the slow-path GMEM store sync once for a batch of slow attachments instead of once per attachment | candidate only: `patches/0024-...`; targeted CTS green; shares the forced slow-store stack win |
| **0025 candidate** | generic clear resolves format, write mask and resolve-buffer IDs once per attachment instead of once per layer/rect | candidate only: `patches/0025-...`; targeted CTS green; no stable measured win in the clear benchmark |
| **0026 candidate** | generic clear emits clear color, operation and CNTL0 setup once per rect instead of once per layer | candidate only: `patches/0026-...`; targeted CTS green; FDM GPU p5 -1.4% in 4/4 rounds, CPU inconclusive |
| **0030 candidate** | `PROFILED` / `PROFILED_IMM` autotune algorithms imply `tune_small`; default bandwidth path unchanged | candidate only: `patches/0030-...`; targeted CTS green; repeated tiny clear passes -4.65% GPU p5 but +10.46% CPU p5 under `TU_AUTOTUNE_ALGO=profiled`, 4/4 rounds; no default change; `results/bench-0030-small-rp.log` |
| **0033 candidate** | D32S8 generic clear emits the plane-invariant GMEM buffer info and CNTL0 setup once per attachment | candidate only: `patches/0033-...`; packet counts 20->17 / 22->19, clear probe and targeted CTS green, clear benchmark flat (`results/bench-d32s8-clear.log`) |
| **0034 candidate** | one `vkCmdCopyImage2` with multiple same-conversion staging regions uses one scratch setup, CCU clean/invalidate/WFI chain and teardown | candidate only: `patches/0034-...`; path proof 96->6 staging warnings, byte-exact readback, targeted CTS green, GPU/CPU p5 wins in 4/4 rounds at grids 4 and 8; medians bimodal (`results/bench-staged-copy-batch-rerun.log`) |
| **0036 candidate** | `vkCmdCopyBuffer2()` emits one A2D setup/teardown for all regions instead of one per region | candidate only: `patches/0036-...`; five setup register writes 16->1, byte-exact multi-region probe, targeted CTS green; no benchmark claim (`results/rd-0036-counts.log`) |
| **0037 candidate** | `vkCmdCopyBufferToImage2()` / `vkCmdCopyImageToBuffer2()` emit one A2D setup/teardown for same-aspect untransformed regions | candidate only: `patches/0037-...`; four common setup writes and SP_A2D_OUTPUT_INFO 32->2, CCU clean 17->2, byte-exact aligned/unaligned probe, targeted CTS green; no benchmark claim (`results/rd-0037-counts.log`) |
| **0038 candidate** | timestamp/AS `vkCmdResetQueryPool()` zeroes available+result with one CP_MEM_WRITE per query | candidate only: `patches/0038-...`; reset packet count 32->16, zero/availability probe, targeted CTS green; no benchmark claim (`results/rd-0038-counts.log`) |
| **0039 candidate** | A7XX LRZ slow clear emits the shared A2D setup/clear value once for both buffers | candidate only: `patches/0039-...`; setup registers 3->2 with destination writes and CP_BLIT unchanged, depth-clear readback probe, targeted CTS green; no benchmark claim (`results/rd-0039-counts.log`) |
| **0040 candidate** | `vkCmdCopyImage2()` emits one A2D setup for same-aspect direct regions | candidate only: `patches/0040-...`; five setup registers 16->1 with CP_BLIT unchanged, byte-exact multi-region probe, targeted CTS green; no benchmark claim (`results/rd-0040-counts.log`) |
| **0041 candidate** | `vkCmdBlitImage2()` emits one A2D setup for regions with matching blit state | candidate only: `patches/0041-...`; five setup registers 16->1 with coordinates and CP_BLIT unchanged, byte-exact multi-region probe, targeted CTS green; no benchmark claim (`results/rd-0041-counts.log`) |
| **0042 candidate** | slow CP_BLIT GMEM store emits one A2D setup per plane instead of per layer | candidate only: `patches/0042-...`; six setup registers 4->1 with destination writes and CP_BLIT unchanged, four-layer byte-exact probe, targeted CTS green; no benchmark claim (`results/rd-0042-counts.log`) |
| **0062** shipped in p63 | a simple multi-layer GMEM store defers its CCU clean until after the layer loop instead of one after every `CP_BLIT` | `patches/0062-...`, numbered 0043 until it joined the release set. Packet side (both arms on `adb5358d556`): 16 `CP_BLIT` on both arms, in-render cleans 16 -> 1, totals 18 -> 3 (`results/rd-0062-counts.log`). Time side, `tests/a740-cp-store-bench.c` ABBA against the p62 library, `TU_DEBUG=gmem`, every run dominant 680 MHz: **-0.96% gpu_ns at 8 layers/517x293** (5.5x the run-to-run floor), **-1.04% at 16 layers/517x293** (7.7x), **-7.63% at 16 layers/13x11** (3.0x) - about 80-115 ns per deferred clean - and neutral at 4 layers/13x11. Controls: the same four shapes without `TU_DEBUG=gmem`, where the autotuner keeps the pass in SYSMEM and the code is not reached, all sit inside the floor. A single-layer store never meets the `layers > 1` gate, so the common case is untouched. Both layer probes byte-exact on the candidate, identical colour hash on the MSAA one; targeted CTS not re-run on this base (`results/bench-0062-cp-store.log`) |
| **0064 shipped in p65, correctness** | a mutable image's own format is a view too: the four format-list predicates answer about `{base} U list`, and the single-member UBWC bypass goes away | `patches/0064-...`; on the 740 an image whose list omits the base (`R8G8_UNORM+{R16_UNORM}`, `R16_UNORM+{R8G8_UNORM}`) stayed tiled+UBWC and read back wrong through the shared view - 1536/2048 and 512/2048 words differ from the control, while the same set written out (`{R16,R8G8}` / `{R8G8,R16}`) is linear and EXACT; with the patch both spellings report the same memreq and 0/2048; self-lists keep UBWC (`R8G8+{R8G8}` 0x2000, `R16+{R16}` 0x3000, `BGRA8+{BGRA8}` 0x3000, identical to p64), suite 94 EXACT / 0 MISMATCH on the release library, no timing claim (`results/fmt-list-base-0064.log`, `results/test-p65-ship.log`). The bug is two-directional: `NV12+{NV12}` reads 0x4000 while `NV12+{NV12,NV12}` reads 0x2000 on p64, because NV12's compat entry is `UNKNOWN_COMPAT` and the old predicate anchored on the first member - with 0064 both are 0x4000. The gen3 half cannot be measured on a 740 (gen2), so it is enumerated instead: `tests/host-format-list-gate-table.c` runs both predicates over the compat table under the gen2 and gen3 property sets - 1266 of 1369 one-member lists change answer, 4494 become incompatible and 7 become compatible, and those 7 are all "list repeats a base the table does not name", the NV12 shape above; no self-list loses the gate (0 of 37). The gen3 branch itself (tiles kept + `is_mutable`) is untouched, only the set reaching it changes (`results/fmt-list-base-gate-table.log`) |
| **0045 candidate** | `vkCmdClearColorImage()` emits one generic clear setup for all ranges | candidate only: `patches/0045-...`; RB_CLEAR_TARGET 9->2 and RB_RESOLVE_CNTL_0 8->1 with per-range state unchanged, eight-layer byte-exact probe, targeted CTS green; no benchmark claim (`results/rd-0045-counts.log`) |
| **0046 candidate** | `vkCmdClearDepthStencilImage()` emits one generic clear setup for all ranges | candidate only: `patches/0046-...`; RB_CLEAR_TARGET 9->2 and RB_RESOLVE_CNTL_0 8->1 with per-range state unchanged, eight-mip byte-exact probe, targeted CTS green; standalone alternative to 0045; no benchmark claim (`results/rd-0046-counts.log`) |
| **0047 candidate** | combined color+depth/stencil generic clear range setup hoist | candidate only: `patches/0047-...`; both clear submits show RB_CLEAR_TARGET 9->2 and RB_RESOLVE_CNTL_0 8->1, reuses 0045/0046 probes, targeted CTS green; supersedes 0045+0046 as a single patch; no benchmark claim (`results/rd-0047-counts.log`) |
| **0048 candidate** | gated 3D/MSAA slow GMEM store emits one setup/teardown for all layers | candidate only: `patches/0048-...`; CACHE_INVALIDATE7 7->4, WFI 13->10, scratch save/restore 8/12->2/3, representative setup writes 4->1, CCU_CLEAN_COLOR 8->5; destination/source/draw packets stay per layer; four-layer MSAA byte-exact probe and targeted CTS green; GPU p5 -41.22% in 8/8 rounds and CPU p5 -10.10% in 7/8 rounds, but candidate is bimodal so no stable median/FPS claim (`results/rd-0048-counts.log`, `results/bench-0048-msaa-store.log`) |
| **0050 candidate** | format-decision naming and invariant: `ubwc_all_formats_compatible` is used only for the UBWC-metadata question, the tiled-reinterpretation question becomes `tu6_tiled_layout_is_format_independent()` with an assert, duplicated `tu_formats.h` declarations removed | candidate only: `patches/0050-...`; behaviour-neutral on gen2, six probes byte-identical and targeted CTS unchanged at 572 / 0 / 381; applies on top of 0051; no benchmark claim (`results/probe-0050-format-decision.log`, `results/cts-0050-targeted.log`) |
| **0051 candidate** | sparse residency self-consistent: format query drops `ubwc_all_formats_compatible`, `fd6_layout.c` keeps sparse images tiled at every level (narrow levels go to the sparse mip tail), create gate tests the computed `tile_mode` | candidate only: `patches/0051-...`; `dEQP-VK.sparse_resources.*` 2144 Pass / 0 Fail / 17258 NS on base becomes 6332 / 0 / 13070; the same suite is 5370 / **962 Fail** / 13070 without the layout half, so the three halves ship as one patch; targeted 953-case list unchanged at 572 / 0 / 381; no benchmark claim (`results/cts-sparse-resources-base.log`, `results/cts-sparse-resources-0051-rev1.log`, `results/cts-sparse-resources-rev2.log`) |
| **0052 candidate, measured null** | `TU_PREDICATE_FIRST_TILE` becomes a driver-side flag, so the LRZ buffer flip is emitted once per tile loop instead of once per gmem tile | candidate only: `patches/0052-...`; builds clean for A740 (`out/lrz-tile-flip`, `.so` sha256 `fe95dd163ea1...`); measured on the many-tile vehicle: 4 ABBA rounds, gpu_ns +0.0% with a 1.2 us baseline spread, while `TU_DEBUG=nolrz` proves LRZ live in the same workload (+12.0%) - so **no performance claim**; the predicted bytes are **now verified** by an RD census (`scripts/rp-cs-census.sh` + `cffdump`, `results/rp-lrz-flip-packet-census.log`): one pass at 5 tiles gives −9 `CP_COND_REG_EXEC`, −6 `CP_REG_TEST`, −4 `CP_EVENT_WRITE7`, −59 dwords, and the chain frame −26/−19/−12 and −178 dwords, decomposing pass by pass into the two passes that flip and the `LOAD_OP_LOAD` pass that only loses its predicate clears; re-measured on a pair differing by 0052 alone: +0.1% and −0.1% gpu, both under 0.2x the floor. What is left is the functional gate, and its tool is broken: `tests/a740-lrz-tile-probe.c` fails all four cases on the unpatched baseline too, so it must be fixed before it can count (`results/rp-bench-vehicle.log` §[5], audit §8 L-1) |
| **Autotune decision quality, measured (became 0053)** | the default `TU_AUTOTUNE_ALGO=BANDWIDTH` estimator misprices GMEM on a many-renderpass shape, and the mispricing is worth double-digit GPU time | measured on `tests/a740-rp-bench.c` rev 2, same `.so` on both arms, 6 ABBA rounds, all runs at the GPU's top clock state: default 862,708 ns vs `prefer_sysmem` 652,630 ns (**+32.2%**), vs `prefer_gmem` 775,677 ns (**+11.1%** - the tuner's mix is worse than either pure mode), and `nolrz` 952,448 ns (**LRZ is worth +10.3%**); the diagnostic build `out/autotune-log` prints the term responsible (`mean_samples * drawcall_bandwidth_per_sample_sum / drawcall_count`, full to SYSMEM, one tenth to GMEM, per-pixel terms equal on the passes that flip); closed as free: the whole-renderpass granularity of `tu_lrz_invalidate()` (-3.3 us, inside the arms' spread); `docs/a740-code-audit-2026-12-01.md` 12.9-12.10, `results/rp-bench-vehicle.log` §[7]-[9] |
| **0053 tile-replay charge, measured, on by default since 0056** | the GMEM side of the render-mode estimator gets the term it is missing - `gmem_bandwidth += (vsc_tile_count - 1) * drawcall_count * 2 MiB` - because the GMEM path re-emits every draw once per tile | `patches/0053-...` + `patches/0056-...`; shipped on, `TU_AUTOTUNE_FLAGS=no_tile_replay` restores the old driver (+0.01% against it on a 7 839 ns floor) and the variable now edits the modifier set instead of replacing it (`no_<name>`, `all`, `none`, eight cases checked on the device); same-build A/B at the GPU's top pstate: five-pass chain **-24.7% gpu_ns / -46% cpu_ns**, landing on its forced-SYSMEM time (the default was worse than both forced modes), depth-tested forward pass **-6..-36%** with every multi-tile cell exactly at the forced optimum, blended-with-loaded-attachment shape unmoved (largest cell movement 0.9%, none slower), and the eight 1-tile cells unreachable by a per-tile charge (still 34-117% wrong); the coefficient sits in a 1.22e6..3.69e6 window bounded by three measured workloads; `results/rp-mode-tile-replay.log`, `results/rp-mode-patch-check-k2m.log`, `docs/a740-code-audit-2026-12-01.md` 12.13-12.14 |
| **A frame with sixteen renderpass identities: what the estimator really decides, and how wrong its coefficient may be** | every mode number measured before was one renderpass per process; the tuner decides per renderpass identity, and the plural questions (does a decision move, what does a set of them cost, how sensitive is the sign) had no vehicle | new `RP_SHAPE=5` in `tests/a740-rp-bench.c`: 16 identities per command buffer from distinct attachment images (what `rp_key` hashes), four extents x four draw counts with depth-tested and blended kinds alternating, and **additive** - the sum of the crossover map's per-cell medians is within 0.28% of the measured cycle, so each decision has a measured optimum to be scored against. Findings: the uncharged default converges to GMEM for all 12 decided identities (equal to `prefer_gmem` to -0.08% on a 13.8 µs floor); the charge moves 5 depth cells to SYSMEM (map: 31-51% faster), breaks 0 of 6 blended cells, oscillates nowhere, and the frame is **-320 755 ns (-5.29%)** where the map predicts -5.81%; the first frames are SYSMEM because `mean_samples` is a read-back counter that arrives ~3 frames late - an estimator property (a single pass shows the same), **free where SYSMEM is the measured optimum** (a blind 1920x1080/8 depth pass runs at 222-233 µs against GMEM's 302 µs) and expensive only where GMEM is right (+27% on frames 0-1 of the 16-identity frame), which bounds its worth to short-lived identities (+1.67 ms one-off: 2.7% of a 10-frame workload, 0.27% of a 100-frame one); and the family's remaining headroom is now bounded too - the perfect per-cell decision is -6.4% from the uncharged default and only **-1.2% from the charged one**; and the coefficient's own uncertainty is bounded rather than admitted: the boundary multiplier `r = (S - G0)/charge` puts the nearest blended break at **2.14x** and the nearest flipped fallback at 0.27x, against a fitted window of 0.58-1.76x, so **no decision moves anywhere inside the window** (`scripts/rp-tile-replay-sensitivity.py`); flip gates in both directions (-0.01% vs the flag, +0.01% vs the pre-0053 driver, -24.29% on the chain, blended pass +0.01%); `results/rp-many-hash.log`, audit 12.22 |
| **0057/0058 what the 10x draw discount actually buys: the read-modify-write, nothing else** | the render-mode estimator charges SYSMEM its draw traffic whole and GMEM one tenth of it, constants its own comment calls randomly chosen; that discount is keyed on the wrong feature, and the tiled path's one real saving is the destination reads it keeps off memory | `patches/0057-...` + `patches/0058-...` (on by default; `TU_AUTOTUNE_FLAGS=no_rmw_coalesce` measurably restores the pre-0057 build - 0 of 4 cells move, the frame +0.0% - and the ten spellings of the variable resolve as intended on both builds, `results/rp-autotune-flags.log`); feature matrix with both modes forced, probe rev 4 `RP_PIPE=0..5`, one pipeline state per row: blending alone loses 19-65%, eight surviving samples per pixel alone lose 10-21%, samples that survive *and* read what is there win 23-28% (`results/rp-mode-feature.log`) - so `coalesced = 2 * (mean_samples - pixels) * rmw_bandwidth_per_sample` replaces the discount and the rest of the draw traffic is charged at full weight; scored over the 57 cells whose own run-to-run spread decides the sign, the discount is wrong in **31** (7.34% of the fastest achievable time), the discount plus the tile-replay charge in **15** (2.33%), this rule in **0**, and on the 43 clock-clean cells 24, 8, 0 (`scripts/rp-mode-rmw-rule.py`); measured with one `.so` and the flag the only difference, forward pass 640x512/8 **-39.2%** on a 52 ns floor landing on its forced-SYSMEM time, blended **-39.3%**, depth-write-off **-17.2%** and **-18.2%**, eight controls unmoved (largest 364 ns); as a default, two builds and no environment difference: **-39.5%**, **-15.0%**, the 16-identity frame **-0.50%** (reproducing the flag to 2%, one identity flipping, no oscillation) and 0..+0.1% in four cells the estimator already had right; the credit also gives the tile-replay coefficient room again - 2.62 MiB of tolerated charge where the discount tolerated none; `results/rp-mode-rmw-rule.log`, audit 12.23 |
| **0059/0060 a render pass of fewer than five draws is refused, not decided** | `get_optimal_mode` returns SYSMEM for those passes before any algorithm runs (`ignore_small_rp`, "Too few draws to tune"), and the reason it gives - a small pass is hard to hash so a tuner can recognise it across command buffers - describes a tuner that learns, not the `BANDWIDTH` estimator the default configuration runs, which keeps no history: for it the early return guarantees the default answer rather than a safe one | `patches/0059-...` (the `SMALL_RP_DECIDE` modifier, off) + `patches/0060-...` (on by default, default mask 0x70); priced *before being written* because `TU_AUTOTUNE_FLAGS=tune_small` is the behaviour minus the patch - one `.so`, the flag the only difference, gpu_ns medians, no FPS: a blended pass with a loaded colour attachment and four draws **-22.0%** at 1280x720 (172 708 -> 134 687 on an 11 406 ns floor, landing on the crossover map's forced-GMEM 134 374), -12.1% at 2560x1440, -15.4%/-5.5% at 640x512/1920x1080 inside their floors, the 16-identity frame **-0.7%**, the d=8 controls unmoved (`results/rp-mode-small-rp.log` sec. 1); the estimator is not being asked to guess - scored over the twelve d=4 cells of the map whose own spread decides the sign it is right in **12 of 12** (`scripts/rp-mode-rmw-rule.py`), and identity by identity on the diagnostic build the two blended d=4 identities go GMEM, the two depth-tested ones are asked and stay SYSMEM, no decided identity moves, each crossing once (sec. 4); as a default, two builds and no environment difference: **-17.3%/-16.2%/-11.3%/-9.4%** on the four blended cells, frame **-44 687 ns (-0.8%)** on a 12 396 ns floor, the passes that keep SYSMEM +53..+261 ns, three controls inside their spread (sec. 5), and the flag reproduces `tune_small` cell for cell (sec. 3) so 0059 is one branch, not a new behaviour; **the cost is identified rather than assumed**: the estimator reads a per-pass GPU counter, so deciding emits a pair of `CP_EVENT_WRITE7` (24 per render pass becomes 26, every render packet identical - `scripts/rp-cs-smallrp-census.sh`, `results/rp-cs-census-smallrp.log`), worth **+0.8%** on a command buffer of 32 tiny clear passes that answer SYSMEM either way and -0.5% recovered by `no_small_rp_decide`, ~170 ns per pass, `secondary`/`clear` inside their spread (sec. 6), CPU not separable at seven rounds (sec. 2); `no_small_rp_decide` is the previous default name for name over thirteen spellings on both builds (`results/rp-autotune-flags.log`); no games, no FPS, no MSAA; audit 12.24 |
| **GMEM/SYSMEM crossover map: the mode estimator has no information on this GPU** | the default decision is measured against both forced modes over 6 areas x 4 draw counts x 2 shapes, and over all 48 cells where it decides it answers GMEM | `results/rp-mode-map.log` (`scripts/rp-mode-map.sh`, forced `prefer_gmem` vs `prefer_sysmem`, same `.so`, 5 ABBA rounds/cell, clock-wrapped; decisions from the diagnostic ICD): with a depth-tested forward pass SYSMEM is **+7% to +116%** faster and the estimator still says GMEM; with a blended pass whose colour attachment is loaded GMEM is **5-37% faster** - so the estimator is right in one shape and wrong in the other by up to 116%, and it is not mis-calibrated but has no term of the kind the map separates (`tu_pass.cc:905-931` charges SYSMEM nothing for a loaded attachment; the GMEM side pays a binning pass and re-emits every draw per bin: 48 `CP_DRAW_INDX_OFFSET` for 8 draws at 5 bins). Of the forms a new GMEM charge can take, the two the code already uses are ruled out by 3.2x and 9x, while a per-draw-per-extra-tile charge fits with 3.2x of room (`scripts/rp-mode-map-fit.py`) - and its tile count has to be read out of the driver rather than computed from a bin size, because the driver picks a tile size per framebuffer (640x512 with colour+depth renders in 1 tile, `scripts/rp-mode-tile-counts.sh`). That charge is candidate 0053, measured in `results/rp-mode-tile-replay.log`. **Closed further (2026-12-02, `results/rp-mode-term-limit.log`):** the generalization that charges the binning pass too, `k * (tiles + alpha) * draws`, admits exactly one alpha - -1, the shipped term - and the marginal cost per draw taken from the map (0.84-1.05x at 3+ tiles, 1.6-3.3x at one tile, `scripts/rp-mode-draw-slope.py`) says why: the extra draw executions in GMEM are free where there are tiles to hide them, so the term is a proxy for the regime, not a measurement of replay, and the eight 1-tile cells need a feature the model does not have. `TU_AUTOTUNE_ALGO=profiled` takes -29.8% on the forward pass and costs +0.05% where the default is right; `docs/a740-code-audit-2026-12-01.md` 12.12-12.13 |
| **The autotuner's lock: priced, and why it stays off** | `profiled` explores forever (1 renderpass in 100 on the mode it measured slower) because its lock needs a 1 ms renderpass; making the lock reachable was tried, measured and rejected | making the duration gate an absolute difference (`FAST_LOCK`, 50 µs, `TU_AUTOTUNE_FLAGS=fast_lock`) does open it - but the whole prize is bounded by what exploration costs, measured against forced modes (exploration off): **0.03-0.54% of median / 0.8-1.1% of mean gpu_ns**, with a 96-341 ns tax floor from devfreq events. Instrumenting the lock check showed the real blocker: the recorded winner flips 22 times in 69 s (the winning mode is sampled 99 of 100 renderpasses, so its average is ~100x fresher than the loser's), so the 30 s window never elapses - and where hysteresis made it elapse, one shape-0 round locked onto the **slower** mode and stayed there for the rest of the run: **+18.2%** at a clean clock, tail exploration 17 cycles in 60 000, because locking writes `sysmem_prob = 0 or 100`, sets `locked`, and `update()` returns forever. Upstream holds the same hazard behind a clock-dependent constant (1 ms at 220-680 MHz ⇒ a ~330 µs pass crosses it during the ramp at process start). `results/rp-profiled-lock.log`, audit 12.18, instrument `scripts/rp-profiled-lock-report.py` |
| **The biggest wait in a tiled frame is one line of the driver** | 16 of the 27 `CP_WAIT_FOR_IDLE` in a GMEM renderpass frame come from a single `tu_cs_emit_wfi()` before `RM6_BIN_RENDER_END`, one per tile, and the frame is 8.4% faster without it | attributed with a census that labels every emit from the macro's expansion point (`patches/diag/0028-wfi-site-census.patch` - the 0027 diagnostic tagged 13 of 35 call sites by hand, which is why these 16 read `site=unknown`): `tu_cmd_buffer.cc:3911`, `tu6_render_tile()`, and the SYSMEM frame has none of them. Priced by guarding just that emit (`patches/diag/0029-tile-end-wfi-cost-probe.patch`, `out/tile-end-nowait`, both arms the same `.so`, only `TU_DEBUG=nowait_tile_end` differs): chain in GMEM **777 968 → 712 916 ns (−8.36%)** on a 4 505 ns floor, −8.34% at 640×512, **−17.99% at 2560×1440**, 3.5–8.0 µs per tile-end wait, and the SYSMEM control (where the line never runs) moves +312 ns on a 1 146 ns floor. Legality of removal is *not* established - the marker is what makes a skipped IB2 legal and the pass's resolves finish here - so this is candidate 0055 behind a many-tile multi-pass pixel-readback gate; `results/rp-tile-end-wfi.log`, audit 12.19. **2026-12-03: the gate is built and the "cheaper wait" narrowing is closed on measurement.** `tests/a740-tile-resolve-probe.c` + `scripts/tile-resolve-gate.sh` check a store→load chain against a CPU-side hash, baseline first, 78 192 640 000 pixel checks, both weak arms clean (it is also 0052's missing functional gate). Three arms in one `.so` (`patches/diag/0030-tile-end-wfi-arms.patch`, `out/tile-end-wmr`): shipped WFI 774 270 ns → `CP_WAIT_MEM_WRITES` 706 302 ns (**−8.78%**) → no wait 704 999 ns (**−9.01%**), the two candidate arms 1 303 ns apart against floors of 1.4–1.6 µs — a weaker wait is indistinguishable from not waiting because it does not order GMEM at all (`adreno_pm4.xml:463`). So the 4 248 ns per tile is the pipeline draining and only waiting *less often* is left, which this host cannot gate on: no in-batch overlap could be produced (competitor's own per-batch gpu_ns −0.4% under three GPU-saturating clients). Retracting the earlier `PRESSURE=1` pass; `results/rp-tile-end-wait-arms.log`, audit 12.20. **2026-12-03: the in-batch question is now answered on this unit.** The two-device probe was corrected (HIGH/MEDIUM share ring 0; raw `MSM_PARAM_PRIORITIES` is 12 = 4 rings) and extended with a GMEM render-pass long batch that carries `CP_SET_MARKER(USES_GMEM)`/`RM6_BIN_RENDER_END` per tile: cross-ring is B-after-A 5/5, a 200-round stress is 0 intrusions, and the driver's histogram confirms 3336 passes all gmem/binned (`results/rp-preempt.log`, audit 12.25). The marker is not a switch point a cross-ring submit can take here, so a local-only 0061 with a `TU_DEBUG` fallback is defensible; the upstream contract is still open |
| **0061 the per-tile wait, off by default** | the line priced above is now dropped by default and 8–18% of a GMEM frame with it | `patches/0061-turnip-tile-end-wfi-default-off.patch`, branch `tile-end-nowait` off the 0059+0060 line, `out/tile-end-drop-wfi` (`.so` sha256 `bf3a99f52bd6...`); `TU_DEBUG=wait_tile_end` restores the old driver, same `.so` both arms and the flag the only difference, gpu_ns medians, no FPS: five-pass GMEM chain **783 177 → 708 749 ns (−9.50%)** at 1600×900 on a 12 344 ns floor, **−8.21%** at 640×512 on a 417 ns floor, **1 724 531 → 1 419 322 (−17.70%)** at 2560×1440 on a 12 344 ns floor, per tile-end ~3.4/4.7/7.8 µs; SYSMEM control −312 ns (−0.05%) on a 1 407 ns floor, where the line never runs. Correctness gate `scripts/tile-resolve-gate.sh` (baseline first, many-tile store→load, 12/12 arms clean over 39 096 320 000 pixel checks, both forced modes) and the marker-bearing cross-ring negative give the local licence; upstream contract for `USES_GMEM`/`RM6_BIN_RENDER_END` still open, so local candidate only - MSAA/compute/games unmeasured; `results/rp-tile-end-0061.log`, audit 12.26. The eight waits that survive it are priced together at **−0.45% / −0.05%** (packet-verified 11→3 WFI, same `.so`), which closes the full-pipeline-wait category: `patches/diag/0031-remaining-wfi-cost-probe.patch`, `results/rp-wfi-rest.log`, audit 12.27 |
| **0048 is on the line: a candidate that was bimodal because nobody labelled the clock** | the MSAA slow GMEM store setup hoist had been held back since 2026-11-30 on a 26–36 µs second mode; re-run under the clock rule it is 8/8 rounds in 12 083…12 135 ns | `patches/0048-turnip-msaa-store-setup-hoist.patch` applies unchanged onto `defb06d2565` → `out/msaa-store-0048` (`.so` sha256 `c930248738167d2a…`, tree `mesa27-msaa-store` @ `034c128fd4c`), now the current ICD. Against its own base: 20 572 → 12 135 ns (**−41.01%**, floor 52 ns, 4/4 paired clock-clean rounds); on the 0061 line: 20 052 → 11 614 (**−42.08%**, floor 52 ns, 5/5 paired rounds) — `scripts/msaa-store-bench.sh`, which wraps each run in `gpu-clock-wrap.py` and drops sub-top-pstate rounds. Four gates on the new build: MSAA layers probe byte-identical (`bad_bytes=0`, same hash), curated CTS **572 Pass / 0 Fail with 0 case-by-case differences** vs the curated baseline (the 19 sparse `image_to_image` cases that read NotSupported in November pass because 0050+0051 are in the line), MSAA-focused CTS 492 cases **76 Pass / 0 Fail both arms, 0 differences** (416 skips: `shaderStorageImageMultisample` 252, sample counts 160), `tile-resolve-gate.sh` **12/12 arms clean, 39 096 320 000 pixel checks**, plus a neutral control on the non-MSAA many-tile frame (**+260 ns on a 6 718 ns floor**). What it is not: a frame or an FPS claim; MSAA-heavy real clients stay unmeasured here; no upstream review. Method note kept in audit 12.29: two of the November "cold" rounds still printed the same median at 220 MHz, so a µs-scale workload is not clock-explained by the label alone — the label is required, not sufficient; `results/bench-0048-reprice.log`, audit 12.29 |
| **The 136 "resolves" of a GMEM frame are not resolves** | audit 12.15 left the resolve engine as the next thing to attribute after the waits; the answer is that the tiled frame issues zero resolves and the rest is already the cheap form | RD dump of the steady-state GMEM submit, decoded with the tree's cffdump, each `event CCU_RESOLVE` paired with the `write RB_RESOLVE_OPERATION` in front of it: **133 ops in the tiled frame + 3 in the sysmem direct-render tail of the same submit, 0 `BLIT_EVENT_RESOLVE`** — 62 per-tile `STORE_AND_CLEAR`, 67 `CLEAR` (and `RB_CLEAR_TARGET` is `CLEAR_MODE_GMEM` on all four in-frame writes), 2 loads, 2 whole-surface stores. Nothing to delete: `tu_pass.cc:954` sets `att->store` from the store op and the store/resolve setup keys off it (`tu_pass.cc:704`, `tu_clear_blit.cc:6470`), so a `DONT_CARE` attachment already issues no per-tile store — the remaining stores are the client's own work. That closes the work-per-frame lever for the non-MSAA tiled path (waits 12.27 + resolves here) and leaves two named open items: MSAA (lever = 0048, row above) and the per-draw state traffic around those stores and the per-draw state traffic around those stores (**157 `CP_SET_DRAW_STATE` inside the tiled
frame — 120 of them `GROUP_ID 10`**), still unattributed. Decode pitfall kept: cffdump prints in-stream writes and end-of-stream state with identical text, so a raw grep for `RB_RESOLVE_OPERATION: {` finds 273 hits for 136 real ops; only `write `-prefixed lines are in the stream; `results/rp-gmem-resolve-census.log`, audit 12.28 |
| **Concurrent binning measured: it works, it is worth 8.4% of a GMEM chain, and the mode decision already beats it** | `tu_allow_concurrent_binning` is off by default with a reason in the source ("regresses performance on desktop games", `tu_drirc_gen.py:31`) and on in freedreno's own a750 CI; `TU_DEBUG=forcecb`/`nocb` set that same field, so both arms are one library | Mechanism first, no steer needed: in the chain's decoded frame the 13 `RM6_BIN_VISIBILITY` regions run on `CP_SET_THREAD_BR` with CB off and on `CP_SET_THREAD_BV` with it on while all 192 `RM6_BIN_RENDER_START` stay on BR - the bin position pass runs beside the fragment work. A per-pass print (`patches/diag/0033-cb-print.patch`) shows the only reason these passes get is `globally disabled`: the LRZ, query and binning gates never fire. Prices (gpu_ns medians, ABBA, top pstate, floor = wider arm's spread): chain/`prefer_gmem` 711 510 → 651 614 **-8.42%** (7.5x floor), forward depth pass/`prefer_gmem` 225 078 → 227 994 **+1.30%** (1.4x), blended pass -0.03%, chain/`prefer_sysmem` -0.04%, chain/default tuner +0.04%. Both signs are the upstream comment measured, and the last row closes the lever: the tuner runs that chain at 654 739, so forced-GMEM-with-CB (651 614) recovers less than the mode error it would be paying for - a default flip is neutral here and -1.30% on single-pass GMEM work, and gating it needs to know a binned pass follows, which streaming recording cannot know (`results/rp-concurrent-binning.log`, audit 12.31) |
| **The shipped line priced against its own base commit** | every per-patch number in this README was measured before the rebase onto upstream `main`, so p63 had no measurement on the commit it is built from | one clean no-patch build of `adb5358d556` (`c058828e801a`) against the p63 release library (`4bbd4fb62879`), same bench (`tests/a740-rp-bench.c`, five-pass chain, 1920x1080), same runner, 6 ABBA rounds: **-13.24% gpu_ns with `TU_DEBUG=gmem`** (17.2x the floor) and **-9.61% under the default tuner** (25.6x). Against the packaged Mesa 26.2.6 the same cells read -13.17% and -9.75%, so the gain is the patches, not a newer upstream. The forced-GMEM cell also re-establishes 0061 on the new base at the frame level: with the mode decision taken away from the autotuner the mode-family patches cannot be in that number, and 13.24% at 14 tiles sits in the 8-18% window audit 12.26 measured for dropping the per-tile wait (`results/bench-p63-stack-vs-stock27.log`). Harness consequence: the second GPU-time mode appears inside top-pstate runs here (one round at 1 277 291 ns against its arm's 915 677), which made the spread-as-floor score a 13% delta as noise; `scripts/run-ab-bench.sh` now keeps each arm's cluster at its fastest top-pstate run and names the dropped runs |
| **The per-command-buffer prologue: 5.25 us of GPU per buffer, and why its 2.0 us AMBLE block is not shipped** | `tu_init_hw()` runs at `vkBeginCommandBuffer()` for every primary command buffer and emits the same ~200 dwords of device-constant setup each time; a client that records many small buffers per frame pays it many times per frame | `tests/a740-many-cb-bench.c` (64 buffers, one submit) on the p63 line plus `patches/diag/0034-prologue-arms.patch`, ABBA, 5 rounds, every run at the top pstate: prologue **5 254 ns of GPU per empty buffer** (7 028 baseline), of which the four AMBLE setups **1 999** (2 036 with a pass), the invalidates 772, the register restore 563, WFI1 517, WFI2 357, `SP_UPDATE_CNTL` inside the floor. Hoisting only the two device-constant `BIN_PREAMBLE` ambles recovers the whole block (-1 920 / -1 965 ns per buffer, same as the unsafe all-four arm). **Not shipped**: the registers are per GPU context, a context is created per queue (`msm_submitqueue_new()`, `MSM_SUBMITQUEUE_ALLOW_PREEMPT`), the device can expose two queues (`emulate_second_queue`), and a command buffer is context-agnostic at record time, so the legal unit is the per-queue first submit (`autotune->on_submit()`), not `tu_init_hw()`. No gate can see the registers either: removing the bin preamble entirely leaves the attachment hashes identical in SYSMEM and forced GMEM, and the preemption stress (3 foreign contexts, 15 000 frames per cell, no new faults) is equally blind. Same run, a bigger lever: one submit per buffer costs **+4 621 ns of GPU per buffer** (634 583 -> 930 312, +46.6%) - `results/rp-many-cb-prologue.log`, audit 12.33. |
| **Two Mesa versions cannot share this GPU** | a Mesa 26.2.6 Vulkan client plus a second client → `gpu fault ring 2 status 00E504E7` + `hangcheck recover`, device lost | this cost us nine faults and one retracted verdict before it was pinned: `scripts/gpu-concurrency-matrix.sh` runs the pairs with both drivers named — 26.2.6 + 27-dev baseline 2/4 device-lost (+2 faults), 26.2.6 + 27-dev patched 4/4 (+4), 26.2.6 alone 0/4, and 27-dev + 27-dev 0/4 in twelve runs including the unpatched build, so the mechanism is the mixed versions, not any patch here. The trigger in our own tooling was a helper process launched without `VK_DRIVER_FILES`, silently falling back to `/usr/lib64/libvulkan_freedreno.so`; every experiment process now names its driver (`HOG_ICD` in the gate, defaulting to the arm under test). Worth upstream attention, not a candidate; audit 12.21 |
| **A dead vertex output is real in the codegen and invisible in hardware** | `nir_opt_varyings` removes nothing for a pipeline created without a consumer, and the vis vertex shader pays for it | measured both halves with one `.so` on both arms (`out/mode-replay-k2m`, sha `1465b8850ab1`, the 0053 build with its flag off, so no arm differs by codegen): disassembly (`scripts/ir2-vs-cost.py`) shows the depth-only pipeline keeping `outputs_written: 0,32-35` with its per-vertex body 36→54 instructions while every pipeline created *with* a fragment stage compiles one identical smaller program — and the GPU does not care: +313 ns on a 1 042 ns floor at 786 432 vertices, where a calibration arm with 256 verified extra FMAs per vertex pins **2.29 ps per FMA per vertex** (~640 FP32 FMAs/clock at 680 MHz), predicting 32 ns. 0.007% of a 436 µs depth-only pass, no parameter traffic either (63 MB/cycle would be 144 GB/s). New `RP_SHAPE=4` + `RP_MESH_HEAVY` vertex vehicle in `a740-rp-bench`; closes IR-2 as a runtime lever, what is left is compile time; `results/ir2-varying-dce-cost.log` |
| **Command-stream census of a rendered frame, and the biggest wait in it** | what one steady-state frame actually contains, decoded from the driver's own RD dumps | `scripts/rp-cs-census.sh` + `scripts/rp-cs-census-report.py` (packets, dwords, cache events, tile markers, and for every full-pipeline wait the packets it sits between); `scripts/rp-flush-census.sh` runs the 0027 WFI diagnostic on the same vehicle by difference between a 1-cycle and a 6-cycle run. One GMEM frame of the five-pass chain: 233 `CP_EVENT_WRITE7` (136 `CCU_RESOLVE`, 35 `CCU_END_RESOLVE_GROUP`), 141 draws for 40 logical ones, 27 `CP_WAIT_FOR_IDLE` - **16 of them between `CCU_END_RESOLVE_GROUP` and `SET_MARKER RM6_BIN_RENDER_END`** - against 57 event writes and 12 waits for the same frame in SYSMEM. That resolve fence is the largest wait category in the tiled path and the next thing to attribute; `results/rp-lrz-flip-packet-census.log` §3, audit 12.15 |
| **GPU clock state, measurement rule** | a gpu_ns number on this host is meaningless without the devfreq state it was taken at | `simple_ondemand`, 50 us polling, 220-680 MHz available; 15 of 16 runs dominant at 680 MHz agree to 2.1%, the one dominant at 475 MHz is 1.41x their median (clock ratio 1.43); instrumented by `scripts/clock-attribution.py` and `scripts/gpu-clock-wrap.py`, wrapped into every `run-rp-bench-ab.sh` run, honoured by `curate-rp-bench-log.py`; this is what the "second mode" of the vehicle was, so no driver change follows from it (`docs/a740-code-audit-2026-12-01.md` 12.6) |
| **NV12 A/B kit** | three diagnostic ICDs isolating 0009: tiled, 0009-reverted fallback, and 0009-reverted linear with a sparse-gate bypass | diagnostic only, not a patch candidate: `docs/re4-nv12-ab-kit.md`, `patches/diag/...`, `out/nv12-ab/{tiled,fallback,linear}/`; built from the pre-drop `1b007224a0a`; two 100 s rounds show no reproducible FPS difference, so 0009 was dropped as a conservative choice, not as a measured FPS fix |

Relations between the patches (details in each header, the `Relations:`
line): 0010 requires 0005 (which adds
`tu6_format_list_swaps_are_uniform()`); 0064 requires 0004, 0005 and 0050 and
ships in p65; 0009 builds on the 0004 refusal;
0013 needs nothing; 0014 needs 0004 only because
`tu6_mutable_format_list_forces_linear()` appears there; 0013 is required for
the 0014 content check (the fill is a buffer->image copy);
the 0015-0026 hoists need nothing and are in the released p61 stack;
the 0030 and 0033-0047 candidates need nothing either and are in no release
(`dc235840b19` is the a740-opt line *through 0034*, so 0036-0047 and 0048 were
first written against it rather than against the p14 HEAD.)
0045 and 0046 are standalone alternatives because both refactor `clear_image_event_blit()`, so apply only one; 0047 combines 0045+0046 as a single patch; 0048 is an independent MSAA store patch and 0062 (the deferred store CCU clean, numbered 0043 until it joined the release set) applies on top of it, because its hunk context is the layer loop 0048 restructured - the number 0049, which the sorted order would have offered next, belongs to the deleted sparse-layout-gate candidate and is not reused; 0051 is the single sparse-residency patch and 0050 (naming refactor) applies on top of it, while 0052 (LRZ flip once per tile loop) touches disjoint files and applies to the base on its own, and 0053 (tile-replay charge in the mode estimator, `TU_AUTOTUNE_FLAGS=tile_replay` when it was measured) applies on top of 0050+0051, with 0056 on top of 0053 making that charge the default and turning `TU_AUTOTUNE_FLAGS` into an edit of the modifier set (`no_<name>`, `all`, `none`) rather than a replacement; 0057 (the read-modify-write credit that replaces the `/10` draw discount, `TU_AUTOTUNE_FLAGS=rmw_coalesce` when it was measured) and 0058 (that credit in `get_default_mod_flags()`) apply on top of 0056, editing the same four files, and 0059 (let the bandwidth estimator decide a pass of fewer than five draws, `TU_AUTOTUNE_FLAGS=small_rp_decide` when it was measured) plus 0060 (that modifier in `get_default_mod_flags()`, default mask 0x70) apply on top of 0058, all four in `tu_autotune.cc` and `tu_pass.cc` - the earlier `0035-...` and `0049-...` files were removed on 2026-12-01 because each of them alone is a worse state than 0051 (0035 alone recreates the linear-sparse mis-addressing hole, 0049 alone leaves sparse unavailable), their measurements stay in `docs/a740-driver-optimization-backlog.md` and `results/` with the sha256 of the deleted files
0006, 0011 and 0012 edit one compat table `fd6_ubwc_compat_mode()` but
different rows of it, and apply together without conflicts (verified 19.11
for the published p14 stack by laying 0001-0014 onto a clean HEAD of
`6dfa32a85f91`: the
resulting tree is byte-for-byte the tree the released `.so` was built from,
and the reverse apply of 0013+0014 followed by a re-apply gives the same).
The same check is made for every release since, by `scripts/make-release.sh`,
against the release's own base commit and the branch the library was built from.
0007 and 0008 are independent of everything.

Since 2026-12-03 the release set (0004-0061, the numbers that are in the ship line) is
re-exported against Mesa `27.0.0-devel` @ `adb5358d556` by `scripts/dump-patch-stack.py`,
which takes each file's diff body from the commit that ships it and keeps the prose header;
the numbers that are candidates only (0030, 0033, 0034, 0036-0047, 0052) still describe the
older base. Laid in the order of that script's `STACK` table onto a clean `adb5358d556`,
all 32 pass `git apply` and the tree is identical to the ship line
(`patches/PATCHES.md` says why the files are generated rather than hand-edited).

0004 is needed for gen2 only (FD730/735/740, FD740v3, A32, X1-45, X1-85):
on gen3 and a8xx it is unreachable, the hole does not occur there.

0009 was a general `tu_image.cc` edit, not a per-chip quirk: it removed the
demotion of NV12 to linear, on the argument that only the compression changes,
not the layout. It is dropped from the working stack now: p14 still shipped
with it, but the A/B in `docs/re4-nv12-ab-kit.md` gave no reproducible FPS
benefit, so upstream's conservative linear fallback is kept. The consequence
is deliberate: NV12 + MUTABLE + `SPARSE_RESIDENCY` now hits 0004's gate and
returns `FEATURE_NOT_PRESENT` instead of taking an unverified tiled path.

0010 applies on top of 0005 (the one that adds
`tu6_format_list_swaps_are_uniform()`) and drops its requirement that
swaps match for single-channel formats. On tiling, no swap for the view
exists: `fd6_pipe2swap()` returns WZYX to every format except
`is_mutable` (`fd6_format_table.c:396`), so the `WXYZ` vs `WZYX`
difference has no representation there and cannot be the cause of
demotion. The block shape is checked for everyone because the tile
layout depends only on the block size (`fd6_layout.c:115`). The
cross-order `{BGRA8, RGBA8}` and NV12 are not affected: there the
disagreement really is about channel order.

**Caveat for 0010, measured on the 740.** The patch changes visibility
through a second view: the `R32_UINT` view returns a word with bytes 0
and 2 swapped, `261120/262144` words differ from the linear path. The
BGRA8 side (fill and readback with the image format) is untouched -
`EXACT 0/262144`. Under D3D12 the divergence is safe: a typed UAV load
of BGRA8 returns `float4` and is read through a view of the resource's
own format, and a resource with `ALLOW_UNORDERED_ACCESS` stays typed
BGRA8, so a raw 32-bit read through an `R32` view is inexpressible in
D3D12. This could not be verified against vkd3d sources - they are not
on the machine - so the caveat rests on the D3D12 specification and on
the measurement. Analysis and logs - `docs/analysis.md` §21.

**0005 and 0006 change nothing for real consumers.** Analysis
`docs/analysis.md` §16.2 (enumeration - `scripts/fmt-list-gate-check.py`):
of the 72 classes in `tests/vkd3d-fmt-classes.h`, exactly two go to
linear on stock - `B8G8R8A8_TYPELESS+UAV` and `B8G8R8X8_TYPELESS+UAV`,
i.e. the very list vkd3d builds for typeless-BGRA8 with
`ALLOW_UNORDERED_ACCESS`. Of the 11 sRGB pairs Zink reaches the
uniform-swap classification with five, but GL hands Zink only
`B8G8R8A8_UNORM` from them, and its pair passes
`tu6_mutable_format_list_ubwc_compatible()` even on stock.

Neither patch reaches those two classes, for different reasons. 0005
does not help because the swap divergence there is not between two
multi-channel formats but between `B8G8R8A8_UNORM` (WXYZ) and
single-channel `R32*` (WZYX) - exactly the case that
`tu6_format_list_swaps_are_uniform()` still rejects. 0006 does not help
because the gate falls not on `B8G8R8A8` vs `B8G8R8A8_UINT` but on
entirely different compat classes: `B8G8R8A8` vs `R32_INT`. Those two
classes are closed by 0010, measured in §21.3, which also shows that the
change affects only raw 32-bit reads through the second view. 0006 is
not part of the ArmadOS working stack
(`0004, 0005, 0007, 0008, 0009, 0010`).

With 0010 on gen2 **no class of `tests/vkd3d-fmt-classes.h` goes to
linear**: linear demotion of vkd3d format lists is removed entirely.
What remains is dropping UBWC, and that is the only unused lever. On
the working stack (`0004, 0005, 0006, 0009, 0010, 0011, 0012`) out of
72 classes, 44 hold UBWC, 0 are linear, 28 live in `tiled, no-UBWC`
mode (before 0011 there were 36; before 0012 and 0010 - 38).

§21.6 dissected those 36 and showed that **26 of them cannot be closed
by anything** - a negative result, not unfinished work. The measurement
(probe CEIL, `results/test-CEIL-*.log`) separates the gate from the
format itself: with `viewFormatCount == 1` the gate returns `true`
unconditionally, so the single image bypasses it entirely, and `memreq`
of a single format vs linear is a statement about the hardware, not
about the rule.

The model reproduces the layout: `scripts/fmt-list-gate-check.py
--stack` gives 36/0/36 (0004-0010 and 0012 - `_SFLOAT` was always
counted in the stack in the model, now it is a ship patch), with
`--exp-0011` (patch 0011) - 44/0/28.

| what | size | can it be fixed |
|---|---|---|
| BC1-BC7, NV12, P010, P016 | 18 | **no.** `vk_format_is_compressed()` and the plane count cut them off before the gate even gets to think |
| `R8_UNORM/UINT/SINT/SNORM`, `R8_TYPELESS` | 5 | **no.** `has_8bpp_ubwc = false` on gen2. A memreq ceiling exists (`0x40000 -> 0x42000` with `FD_DEV_FEATURES=has_8bpp_ubwc=1`), but the contents under UBWC are corrupted: nonmut roundtrip `65536/65536`, all zeros (`results/test-r8-has8bpp-on.log`). The flag protects against corruption (the same bug as on a6xx gen2), keep it false |
| `R32G32B32_TYPELESS/UINT/SINT` | 3 | **no.** No ceiling in the measurements |
| `R16_*`, `R10G10B10A2_*` | 8 | **yes.** A ceiling exists and the gate removes it - `patches/0011-...` |
| `B8G8R8A8/B8G8R8X8_TYPELESS+UAV` | 2 | **no.** The list holds two different compat classes - `B8G8R8A8_UNORM` and `R32` |

Caveat for 0011 of its own: the change also affects `R16` views, and the
contents under UBWC were never checked with a byte roundtrip - probe
CEIL measures only `memreq`.

Caveat for 0012 of its own: fast-clear is not covered by a byte
roundtrip - the driver does not compare clear metadata against the
format interpretation, and a wrong value will only show where an
application does a fast-clear through a view with float interpretation.
No probe closes this; the risk is recorded in the patch header.

Caveat for 0014 of its own: it changes tiling only, not compression - a
no-list mutable image still loses UBWC exactly as in stock (`ubwc_list`
in `tu_image_init()`). And the content check is a fill/readback in the
base format; a read through a *different* member of the same class is
justified by the layout argument, not measured. Both points are in the
patch header and `docs/analysis.md` §21.12.

Patches **0007** (`TU_FORCE_PROPS`, diagnostics only) and **0008**
(`gen2`: `has_generic_clear` + `r8g8_faulty_fast_clear_quirk`, renamed
in Mesa 27 to the quirk `QCTDD12766770_r8g8_fc_alignment`) live in
`patches/` but are not in the README table - by definition 0007 must
not work without environment variables, 0008 is switched by the device
table.

The numbering of `experiments/` and `patches/` **cannot collide**: the
probes are `exp-N`, the patches are `000N`. The cross-order tiled+UBWC
probe is `experiments/exp-6-cross-order-list-tiled-ubwc.patch`
(analysis - `docs/analysis.md`, §16, §16.1 and §16.2: neither vkd3d nor
Zink has any consumers of such lists), while the patch
`0006-turnip-b8g8r8a8-int-compat-type.patch` adds `FD6_UBWC_B8G8R8A8_INT`.
Which experiment went into which patch and which of those is already in
mesa - the "Experiment -> patch -> mesa" table in the section below.

### About the build image

Rebuild the driver with the container
`localhost/mesa-build-fedora44-wsi-glslang`. The image
`mesa-build-fedora44-full` is the result of a `podman commit` (section
15 of `docs/analysis.md` -> now 19), and it lacks the WSI-devel
packages without which ninja fails at link time. Details and contents
verification - section 19.

## Patch-to-mesa commit mapping

The `0001-00XX` numbering is kept only here, in turnip-patches: it is
the internal queue of the stack and experiments, referenced by `docs/`,
`results/`, `experiments/` and the patch headers. In
[keks2293/mesa](https://github.com/keks2293/mesa) commits carry no
numbering and follow the usual mesa style: subsystem prefix + imperative
description, without `000N` and internal stage numbers.

Branches in mesa:

- **`fix-auth`** - author keks2293, the original (Russian) messages;
- **`fix-auth-en`** - the same tree, messages translated into English
  with the context preserved, in mesa style.

This repository follows the same scheme: the `fix-auth` branch carries
the original Russian messages, `fix-auth-en` the same 39 commits with
all messages translated into English (semantically, keeping the
`0001-00XX` numbering, tables, file references and artifacts).

| Patch / stage | Area | mesa commits (`fix-auth` -> `fix-auth-en`) | mesa-style subject (EN) |
|---|---|---|---|
| 0001-0003 | image build | `3bb596f` -> `f16b56c` | `armada: stock image patches 0001-0003` (unchanged) |
| 0004 | `turnip/sparse` | `4ca598f` -> `9ad3ab7` | `turnip: sparse: relax sparse residency gating and refine linear/sparse image creation checks` |

`VK_EXT_device_generated_commands` is not a patch and is not tracked here: it
is a separate driver development line: its commits are the branches `dgc` and
`dgc-27` of the mesa repo at `../mesa27-src` (a worktree over them is created on
demand, see rule 9 below), while its docs, probe rigs and game logs
live in `../dgc`. Patches `0005`,
`0006`, `0009-0014` have not been moved to mesa yet - the mapping grows as
things are ported.

### Experiment -> patch -> mesa

File names are shortened (all live in `experiments/`); what each showed
and its logs - `experiments/README.md` and `docs/analysis.md`. Experiments
never go to mesa themselves - only their results do, as `patches/000N`.

| Experiment | What it showed | -> Patch | mesa commit |
|---|---|---|---|
| `exp-1-ubwc-all-formats-compatible-a7xx-gen2` | negative result: gen2 cannot reinterpret UBWC on a format change | — | — |
| `exp-2-force-is-mutable` | isolation: MUTABLEEN itself breaks reads | — | — |
| `exp-3-no-sparse-create-refusal` | game run: 0004's create refusal and the "GPU does not meet the minimum requirements" message (§9) | — (checks `0004`) | — |
| `exp-4-force-wzyx-when-mutable` | the MUTABLEEN corruption lies entirely in swap | — | — |
| `exp-5-ubwc-on-without-mutableen` | the capability is not there, not "the bit is harmful" | — | — |
| `exp-6-cross-order-list-tiled-ubwc` | mechanically survives, but neither vkd3d nor Zink builds such lists (§16) -> rollback | — | — |
| `exp-7-nv12-keep-tiling` | N2 (NV12 + MUTABLE + SPARSE): `FEATURE_NOT_PRESENT` -> `SUCCESS` (§18) | `0009` | not moved yet |
| `exp-8-sfloat-int-ubwc-compat` | 5 TYPELESS classes gain UBWC, 31 -> 36 classes (§20.5) | `0012` | not moved yet |
| `exp-9-single-channel-swap-vacuous` | exactly 2 of 72 classes get tiling (§21.3) | `0010` | not moved yet |
| `exp-10-is-mutable-without-ubwc` | is_mutable alone does not break anything (§21.4) | — | — |
| `exp-11-ubwc-compat-r16-and-10bit` | 8 of 72 classes with UBWC, the gate is what lifts it (§21.6) | `0011` | not moved yet |
| `exp-12-ubwc-bc-stageA/stageB` (retired 18.11, files removed) | the HW A740 does BC+UBWC: CEIL nonmut > lin (BC1 `0x20000` → `0x22000`, BC3/7 `0x40000` → `0x44000`), the list path keeps UBWC after stage B. Not shipped: not a perf lever (RE4 BC textures are sparse, UBWC is forbidden for them regardless - §21.9), and stacking lossless compression on BC is a deliberate industry norm (AMD DCC and Intel CCS exclude block formats too); the files are restorable from history `39e103d`. Its verification thread found a real defect instead - the r2d readback zero-windows (bugs-found Bug 2, §21.8) | — | — |
| `exp-13-i2b-ccu-clean-env-bundle` + `exp-13b-b2i-ccu-clean-candidate` | the r2d readback defect is root-caused: A7XX CP_BLIT writes sit in the CCU, the public copy commands emit no clean and an outside-renderpass barrier emits nothing mid-submit, so the next reader in the same submit sees pre-copy memory. One `FD_CCU_CLEAN_COLOR`+WFI = 91/91 EXACT (§21.10); mesa main has the same gap | `0013` | not moved yet |
| `exp-14-image-inventory` | byte budget per created image (`TU_IMG_INV=1`): 4062 MiB of 7977 are `MUT listn=0` in linear, i.e. the target of 0014 | `0014` | not moved yet |
| `exp-15-b2i-sync-env-bundle` | 16 forms of the post-b2i cache op: mode 7 (lazy `CCU_CLEAN_COLOR\|WAIT_FOR_IDLE` bits) is 94/94 over 3 repeats and the cheapest; blit-cache modes fail, invalidate modes pass but cost two events (§21.11) | `0013` | not moved yet |

## What was verified by measurement

- **UBWC is enabled on A740** for regular images: probe G gives
  `0x102000` vs `0x100000` for the linear control. "UBWC is disabled"
  refers to mutable lists without a common compat type and to the
  sparse path, not to the device.
- **sparse + UBWC is a structural blocker, not a hardware limit.**
  Metadata lives in a separate `fdl_layout` plane, and
  `vkGetImageSparseMemoryRequirements` and `fdl_sparse_miptail_*`
  compute requirements from the data plane only, so no reported range
  covers the metadata.
- **`MUTABLEEN` does not work on gen2** - the main result, closing the
  open question. Enabling the flag breaks reads, and isolating it with
  an experiment shows that the bit itself breaks, not "something else
  turned on": with forced MUTABLEEN `T-tr` gives 261120/262144
  mismatches instead of 0, with the format pair unchanged. The data is
  intact, the channel order is broken. Details and tables -
  `docs/analysis.md`.
- **8-bit integer sampling works correctly on A740** (probe R: a real
  `R8G8B8A8_UINT` + usampler - EXACT). The apparent 8888-INT read
  anomaly is the specified "poison" value for an UNORM image with a
  usampler, i.e. a test artifact, not a bug.

## Quick start

A short list; the podman invocations and the step order are in the
"Build and tests" section below.

```sh
scripts/build-turnip.sh            # Mesa + patches, turnip only, KMD=msm
scripts/build-turnip-mesa27.sh     # Mesa 27.0-devel: build dir and ccache in /tmp (the rules below)
scripts/rebuild-turnip-msm.sh      # incremental, if only flags changed
scripts/build-test.sh              # build the test (in the container)
scripts/run-test.sh ""                       results/test-stock.log
scripts/run-test.sh out/freedreno_icd.json    results/test-patched.log
scripts/run-experiment-mutableen.sh          # re-check the MUTABLEEN conclusion
scripts/run-game.sh stock 300                # the game (RE4, DX12) on the packaged driver
scripts/run-game.sh patched 120              # the game on the patched one (VK_DRIVER_FILES)
scripts/fdperf-sample.sh 140 1000 out [cfg]  # per-block GPU counters (root; docs/fdperf-a7xx.md; cfg: fdperf.cfg / fdperf.cfg-vertex)
scripts/fdperf-analyze.py <file> [tsv]       # turn fdperf samples into per-block load (busy%)
scripts/fdperf-align.py <tsv> <freq> <csv> <epoch>  # overlay the windows on the MangoHud CSV + cur_freq
```

Launching the game requires `CWD` = the game folder: otherwise RE4
writes an empty `local_config.ini` to the wrong place and you get a
black screen. Details - section 8 of the analysis.

The driver is handed to the loader through `VK_DRIVER_FILES` and its
own ICD manifest - `/usr` on the device must not be touched, and
`sudo` requires a password. Section 7 of the analysis describes this
in detail.

**Do not run the build and the game at the same time.** The device
memory (7.3 GB) is shared with the GPU; the game together with
`ninja -j$(nproc)` pushes the system into OOM - the cursor freezes and
a reboot is needed. `scripts/build-turnip.sh` checks for a running
Wine before starting.

Build images: `localhost/mesa-build-fedora44-wsi-glslang` (built from
the two Containerfiles in `container/`). `-Dplatforms=` in
`scripts/build-turnip.sh` affects more than the test: without the WSI
extensions the driver fails `vkCreateInstance` under proton, see
section 9 of the analysis.

## Build rules (cache in `/tmp`)

`/var` is the SD card (`mmcblk0p3`); every Mesa rebuild writes hundreds
of megabytes of objects and cache and wears it out. Therefore:

1. **The cache and the build directory live in `/tmp`** (tmpfs, nothing
   reaches the card): `CCACHE_DIR=/tmp/opencode/ccache`,
   `CCACHE_MAXSIZE=1G`, `BUILD=/tmp/opencode/mesa27-build`. On the SD
   card - only the sources (once, ~0.5 GB) and reads.
2. **`-j2`**, not `-j$(nproc)`: the 7.3 GiB of RAM are shared with the
   GPU.
3. **Do not build while the game is running** (the script checks for
   `re4.exe`/`wine`).
4. **Never use `git checkout` in the patched tree** - only `git apply -R`.
5. **Clean up after yourself**: `rm -rf $BUILD`, `ccache -C` when the
   tmpfs is full.
6. **The container storage in `/tmp` too**, if the image is missing:
   `podman --root /tmp/opencode/containers/storage --runroot
   /tmp/opencode/containers/run`.
7. **No reboot is needed**: the driver is handed over through
   `VK_DRIVER_FILES`.
8. **One working tree per built line, created with `git worktree add`, never
   `cp -a`.** `/var/home/armada/opencode/mesa27-src` is the only object store;
   a candidate is a branch there (`a740-opt` is the `dc235840b19` line - the
   ship stack 0001-0014 plus candidates 0015-0034, untouched by 0036+ -
   `measured-2026-12-01` is the tree behind the current artifacts) or a `git apply` / `git apply -R` of one file from `patches/` in
   that tree. A copied tree keeps the `.git` *file* of its parent, so the
   copies share HEAD and index: `git status`, `git apply --check` and commits
   then describe a different tree than the directory they run in. The unit of
   comparison is the artifact in `out/<name>` (`.so` + ICD + sha256), not a
   copy of the repository.
9. **A reboot wipes `/tmp`**, cache and driver binaries included, so two habits
   make it cheap: copy the built `.so` and its ICD to `out/<name>` immediately
   after linking (nothing measured should ever live only in tmpfs), and keep the
   measured source state as a commit in `mesa27-src` (objects are on the card).
   Back up the ccache before a reboot with
   `tar -C /tmp/opencode -cf /var/home/armada/opencode/backups/ccache-a740.tar ccache`
   (~190 MB; without it a turnip rebuild is ~40-60 min at `-j1`). After the
   wipe: `git -C /var/home/armada/opencode/mesa27-src worktree prune`, then
   `git worktree add /tmp/opencode/mesa27-a740-opt measured-2026-12-01`.
10. **Whatever is meant to be measured twice lives on the card.** Benchmarks,
   probe binaries and read-only audit worktrees go under
   `/var/home/armada/opencode` (`bench/` for the first two, an audit worktree
   over a branch of `mesa27-src` for the third, rule 9); `/tmp` holds only the
   build directory, the ccache and raw
   logs. The reboot of 2026-12-01 cost two driver binaries that the docs cite
   by sha and that existed only in tmpfs (`7b6402ef7932…`, `45e0fd94a85f…`,
   unrecoverable), together with the glmark2/vkmark binaries - which is also
   why `scripts/run-game-ab.sh` writes `so_sha256` next to every CSV it keeps.

   Working trees are not where the disk goes, though, and 03.12.2026 measured it
   instead of assuming: ten mesa copies (three clones of the p14 line and seven
   worktrees, `du` total ~3.4 GB) were removed with `git worktree remove` - the
   commits stay as branches of `mesa27-src`, so each tree comes back with rule 9 -
   and the filesystem returned **0.5 GB**, because on btrfs those copies share
   file extents with the tree they were made from. Space here is logs and
   artifacts: `results/raw` was 8 GB of deqp and game output against 16 MB of
   committed results, `out/` 2 GB of driver builds. The raw logs are text and
   compress ~30x (`cts-0030-full-runner.log`: 305 MB -> 9 MB), so a full CTS run
   kept as gzip costs a few hundred MB, and `git ls-files results` says which of
   them the docs actually cite.

The full breakdown (the rebase matrix on 27.0-devel, the space budget,
the commands) - [`docs/mesa-27-plan.md`](docs/mesa-27-plan.md).

## Build and tests

There is no compiler on the device: both the driver and the test are
built in podman. Both builds expect the same mounts - the Mesa tree at
`/src`, the `build/` directory at `/out`, the repository at `/repo`:

```sh
REPO=/var/home/armada/opencode/turnip-a7xx-dx12
WORK=/var/home/armada/opencode/build
IMG=localhost/mesa-build-fedora44-wsi-glslang
```

The `build/ccache` directory lives inside the image container, so to
share the cache between runs add `-v $HOME/.cache/ccache:/ccache`.

### Driver

Sources with the patches applied - `$WORK/mesa-rp6`. A new patch is
applied and reverted with `git apply`; do not use `git checkout` - it
destroys the uncommitted stack (0005-0010 were already lost that way).

```sh
cd $WORK/mesa-rp6
git apply $REPO/patches/0011-turnip-ubwc-compat-r16-and-10bit.patch   # example

# full rebuild (rm -rf build + meson setup, minutes):
podman run --rm -v "$PWD":/src:Z -v "$WORK":/out:Z -v "$REPO":/repo:Z \
    $IMG bash /repo/scripts/build-turnip.sh

# incremental (same code change, no setup from scratch):
podman run --rm -v "$PWD":/src:Z -v "$WORK":/out:Z -v "$REPO":/repo:Z \
    $IMG bash /repo/scripts/rebuild-turnip-msm.sh

# revert:
git apply -R $REPO/patches/0011-turnip-ubwc-compat-r16-and-10bit.patch
```

The output is `$WORK/out/libvulkan_freedreno.so` and
`$WORK/out/freedreno_icd.json` - this is what gets handed to the
loader via `VK_DRIVER_FILES`. Look for the result in `out/`, not in
the root of `build/`: the manifest points into `out/`, and a stale
copy looks like "the patches were not applied" (analysis, §6).

### Test

```sh
# build (the script installs missing devel packages itself; dnf access required):
podman run --rm -v "$REPO/tests":/work:Z -v "$WORK":/out:Z -v "$REPO":/repo:Z \
    $IMG bash /repo/scripts/build-test.sh

# run on the device - the video/render groups are required and the game must be closed:
source $REPO/scripts/env.sh
$REPO/scripts/run-test.sh ""                $REPO/results/test-stock.log
$REPO/scripts/run-test.sh "$RP6_TURNIP_ICD" $REPO/results/test-patched.log
```

The run takes seconds and the log is written in full - there is no
point filtering probes. Ready-made logs live in `results/`; if a log
is missing the build was never run, see `build-test.sh`.

### Hardware-free verification

The gate model computes the layout of all 72 vkd3d classes straight
from the sources:

```sh
cd $REPO
python3 scripts/fmt-list-gate-check.py --stack            # 0004-0010 + 0012: 36/0/36
python3 scripts/fmt-list-gate-check.py --stack --exp-0011  # + 0011: 44/0/28
```

### Experiments

Any patch from `experiments/` is checked with an "apply -> rebuild ->
run -> revert" loop; the expected result of each is in
`experiments/README.md`:

```sh
cd $WORK/mesa-rp6
git apply $REPO/experiments/<patch>.patch
# rebuild the driver (see above), then run the test (see above)
git apply -R $REPO/experiments/<patch>.patch
```

### Games

```sh
$REPO/scripts/run-game.sh patched 300   # RE4 (DX12), driver from build/out
$REPO/scripts/run-game.sh stock 300     # RE4 on the packaged driver
$REPO/scripts/run-wtno.sh 180           # WNO (OpenGL, turnip not involved)
```

## Status

**12_0 achieved on a live application.** The gate lift is confirmed
twice: by measurement on our own test (`sparseResidencyImage2D=1`) and
by the log of the running game - the device is created at 12_0, the
`0xc000 is not supported` rejection is gone (only `0xc100` remains -
that is 12_1: `ROVsSupported` requires
`VK_EXT_fragment_shader_interlock`, not implemented in Turnip).
Analysis - section 9 of the doc, log - `results/game-patched.log`.

The side effect for which the gate was lifted is now visible in
action: the game on 12_0 does not reach a window. Within 200 s the
swapchain never comes up, and on screen is a window reading "your GPU
was not supported". That is the game's own rejection, not proton's:
the log is clean, not a single `err:` and not a single `Exception`,
and the game reaches `d3d12_device_CheckFeatureSupport` and raises the
shader cache - i.e. the 12_0 path works, what breaks is a capability
check.

**The cause of the rejection was found - it is not the patches'
gate.** The game requires SM 6.6, which is granted by condition 6.2
in vkd3d: `shaderDenormPreserveFloat32`, which Turnip takes from the
driconf option `tu_enable_softfloat32`, enabled in
`00-turnip-defaults.conf` **only for the `vkd3d` engine**. The path to
driconf is baked into the binary from the build `prefix`, and our
build had `prefix=/out/usr` - the driver looked for
`/out/usr/share/drirc.d`, which does not exist on the device. The
packaged driver is built with `prefix=/usr` and reads
`/usr/share/drirc.d`. `vulkaninfo` did not show this: its engine name
is not `vkd3d`, so both drivers report `Preserve32 = false`.

**The game works.** Verified by runs: `VKD3D_SHADER_MODEL=6_6` on the
patched driver (`results/game-patched-sm66.log`); stock with
`VKD3D_FEATURE_LEVEL=12_0` (`results/game-stock-flforce.log`); and a
clean run on the rebuilt driver - neither `DRIRC_CONFIGDIR` nor
`~/.drirc`, SM 6.6 comes up by itself and the force never applies
(`results/game-patched-clean.log`).

Analysis - section 10 of the doc. The build fix (`--prefix=/usr` in
`scripts/build-turnip.sh`) removes the cause: the driver reads the
same `/usr/share/drirc.d` as the packaged one, and SM 6.6 comes up by
itself on any launch - from Heroic, from a console, from our scripts.
The interim workarounds (`DRIRC_CONFIGDIR`, `~/.drirc`) were removed
rather than kept "just in case": they would mask the cause, and the
next debugging session would look for it in the wrong place.

**Performance.** 13 fps in the game is a GPU limit, not vsync and not
CPU: `gpu_load` 85-99%, core 680 MHz, 68-71 °C without throttling,
55-70 fps in the menu. Measured via MangoHud (`HUD=1` - overlay,
`HUDLOG=90` - also CSV), analysis in section 11. Still open: how much
of those 13 fps `softfloat32` eats - that needs RE4's built-in
benchmark, not a manual scene.

**The DX11 probe failed:** the game does not read
`[Render] Capability` from `local_config.ini` and overwrites it back
(section 11.2). The command-line key was not tried. The value of such
a check is limited: DX11 goes through DXVK and does not touch our
patches - they must be checked on a different DX12 game.

Still unverified: vkd3d's reaction to `VK_ERROR_FEATURE_NOT_PRESENT`
for mutable+sparse without a format list - three probes (E, F, B)
that used to be created successfully on stock are now rejected by
design of 0004, while vkd3d sets `MUTABLE_FORMAT_BIT` broadly and not
always together with a list.
